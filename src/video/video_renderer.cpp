#include "video/video_renderer.h"

#include <d3dcompiler.h>

#include <algorithm>
#include <cstring>

#include <spdlog/spdlog.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

using Microsoft::WRL::ComPtr;

namespace mar::video {
namespace {

constexpr std::size_t kMaxInputQueue = 120;   // ~2 s at 60 fps
// Decoded frames wait for their presentation time (~latency + sender lead, 200 ms+ at 60 fps =
// 12+ frames), so the queue and the decoder's surface pool must be deep enough for that.
constexpr std::size_t kMaxDecodedQueue = 24;
constexpr int kExtraHwFrames = static_cast<int>(kMaxDecodedQueue) + 4;

const char kShaderSource[] = R"(
struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
// rot: clockwise rotation of the picture (0/90/180/270). Screen position (u, v) samples the frame
// at the same place as input::UnrotateNormalized, so touch and picture agree.
cbuffer Rot : register(b0) { uint rot; uint3 pad; };
VSOut vs_main(uint id : SV_VertexID) {
  VSOut o;
  float2 uv = float2((id << 1) & 2, id & 2);
  float2 s = uv;
  if (rot == 90) s = float2(uv.y, 1 - uv.x);
  else if (rot == 180) s = float2(1 - uv.x, 1 - uv.y);
  else if (rot == 270) s = float2(1 - uv.y, uv.x);
  o.uv = s;
  o.pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
  return o;
}
Texture2D ty : register(t0);
Texture2D tuv : register(t1);
SamplerState s : register(s0);
float4 ps_main(VSOut i) : SV_TARGET {
  float y = ty.Sample(s, i.uv).r;
  float2 c = tuv.Sample(s, i.uv).rg;
  y = (y - 16.0 / 255.0) * (255.0 / 219.0);
  c = (c - 128.0 / 255.0) * (255.0 / 224.0);
  float r = y + 1.5748 * c.y;
  float g = y - 0.1873 * c.x - 0.4681 * c.y;
  float b = y + 1.8556 * c.x;
  return float4(saturate(float3(r, g, b)), 1.0);
}
// Rotated VP output (BGRA) when the Video Processor cannot rotate by itself.
Texture2D trgb : register(t2);
float4 ps_rgb(VSOut i) : SV_TARGET { return float4(trgb.Sample(s, i.uv).rgb, 1.0); }
)";

std::string AvErr(int err) {
  char buf[AV_ERROR_MAX_STRING_SIZE] = {};
  av_strerror(err, buf, sizeof(buf));
  return buf;
}

// Scans Annex-B start codes for an IDR / parameter-set NAL unit.
bool IsKeyframe(const std::uint8_t* d, std::size_t n, bool h265) {
  for (std::size_t i = 0; i + 3 < n; ++i) {
    if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) {
      const std::uint8_t b = d[i + 3];
      if (h265) {
        const int t = (b >> 1) & 0x3F;
        if (t == 32 || t == 33 || (t >= 16 && t <= 21)) return true;
      } else {
        const int t = b & 0x1F;
        if (t == 5 || t == 7) return true;
      }
      i += 2;
    }
  }
  return false;
}

AVPixelFormat GetHwFormat(AVCodecContext* ctx, const AVPixelFormat* fmts) {
  for (const AVPixelFormat* p = fmts; *p != AV_PIX_FMT_NONE; ++p) {
    if (*p == AV_PIX_FMT_D3D11) return *p;
  }
  spdlog::warn("D3D11VA not offered by the decoder for this stream; using software output");
  (void)ctx;
  return fmts[0];
}

}  // namespace

VideoRenderer::VideoRenderer() = default;
VideoRenderer::~VideoRenderer() { Shutdown(); }

bool VideoRenderer::Init(HWND hwnd, const VideoOptions& opts, sync::MediaClock* clock) {
  hwnd_ = hwnd;
  opts_ = opts;
  clock_ = clock;
  want_hw_ = opts.hw_decode;
  vsync_ = opts.vsync;
  late_drop_ms_ = opts.late_drop_ms;
  latency_ms_ = opts.latency_ms;
  if (!CreateDevice() || !CreateSwapChain()) return false;
  shader_ready_ = CreateShaderPath();
  if (!shader_ready_) spdlog::warn("Shader render path unavailable");
  CreateHwDeviceContext();
  pkt_ = av_packet_alloc();
  sw_frame_ = av_frame_alloc();
  nv12_frame_ = av_frame_alloc();

  running_ = true;
  decode_thread_ = std::thread([this] { DecodeLoop(); });
  render_thread_ = std::thread([this] { RenderLoop(); });
  return true;
}

void VideoRenderer::Shutdown() {
  if (running_.exchange(false)) {
    in_cv_.notify_all();
    out_cv_.notify_all();
    if (decode_thread_.joinable()) decode_thread_.join();
    if (render_thread_.joinable()) render_thread_.join();
  }
  ClearDecodedQueue();
  ReleaseLastFrame();
  CloseDecoder();
  if (pkt_) av_packet_free(&pkt_);
  if (sw_frame_) av_frame_free(&sw_frame_);
  if (nv12_frame_) av_frame_free(&nv12_frame_);
  if (sws_) {
    sws_freeContext(sws_);
    sws_ = nullptr;
  }
  if (hw_device_) av_buffer_unref(&hw_device_);
  vp_inputs_.clear();
  rot_view_.Reset();
  rot_srv_.Reset();
  rot_tex_.Reset();
  vp_output_view_.Reset();
  vp_.Reset();
  vp_enum_.Reset();
  rtv_.Reset();
  swap_chain_.Reset();
  video_context_.Reset();
  video_device_.Reset();
  context_.Reset();
  device_.Reset();
}

// ---- Device setup -----------------------------------------------------------------------------

bool VideoRenderer::CreateDevice() {
  const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
                                      D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
  UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
  D3D_FEATURE_LEVEL got{};
  HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels,
                                 ARRAYSIZE(levels), D3D11_SDK_VERSION, &device_, &got, &context_);
  if (FAILED(hr)) {
    spdlog::warn("D3D11 device with video support failed (0x{:08x}); retrying without", static_cast<unsigned>(hr));
    flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels, ARRAYSIZE(levels),
                           D3D11_SDK_VERSION, &device_, &got, &context_);
  }
  if (FAILED(hr)) {
    spdlog::error("D3D11CreateDevice failed (0x{:08x})", static_cast<unsigned>(hr));
    return false;
  }
  ComPtr<ID3D11Multithread> mt;
  if (SUCCEEDED(context_.As(&mt))) mt->SetMultithreadProtected(TRUE);
  device_.As(&video_device_);
  context_.As(&video_context_);

  ComPtr<IDXGIDevice> dxgi_dev;
  ComPtr<IDXGIAdapter> adapter;
  DXGI_ADAPTER_DESC ad{};
  if (SUCCEEDED(device_.As(&dxgi_dev)) && SUCCEEDED(dxgi_dev->GetAdapter(&adapter))) adapter->GetDesc(&ad);
  char name[128] = {};
  WideCharToMultiByte(CP_UTF8, 0, ad.Description, -1, name, sizeof(name), nullptr, nullptr);
  spdlog::info("D3D11 device: {} (feature level {:x}, video device {})", name, static_cast<unsigned>(got),
               video_device_ ? "yes" : "no");
  return true;
}

bool VideoRenderer::CreateSwapChain() {
  ComPtr<IDXGIDevice> dxgi_dev;
  ComPtr<IDXGIAdapter> adapter;
  ComPtr<IDXGIFactory2> factory;
  if (FAILED(device_.As(&dxgi_dev)) || FAILED(dxgi_dev->GetAdapter(&adapter)) ||
      FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) {
    spdlog::error("DXGI factory lookup failed");
    return false;
  }
  ComPtr<IDXGIFactory5> f5;
  if (SUCCEEDED(factory.As(&f5))) {
    BOOL allow = FALSE;
    if (SUCCEEDED(f5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow, sizeof(allow))))
      tearing_supported_ = allow == TRUE;
  }
  DXGI_SWAP_CHAIN_DESC1 sd{};
  sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  sd.SampleDesc.Count = 1;
  sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  sd.BufferCount = 2;
  sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
  sd.Flags = tearing_supported_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
  HRESULT hr = factory->CreateSwapChainForHwnd(device_.Get(), hwnd_, &sd, nullptr, nullptr, &swap_chain_);
  if (FAILED(hr)) {
    spdlog::error("CreateSwapChainForHwnd failed (0x{:08x})", static_cast<unsigned>(hr));
    return false;
  }
  factory->MakeWindowAssociation(hwnd_, DXGI_MWA_NO_ALT_ENTER);
  spdlog::info("Swap chain: flip-discard, tearing {}", tearing_supported_ ? "supported" : "not supported");
  return true;
}

bool VideoRenderer::CreateShaderPath() {
  ComPtr<ID3DBlob> vs_blob, ps_blob, errors;
  HRESULT hr = D3DCompile(kShaderSource, sizeof(kShaderSource) - 1, "nv12", nullptr, nullptr, "vs_main",
                          "vs_4_0", 0, 0, &vs_blob, &errors);
  if (FAILED(hr)) {
    spdlog::error("VS compile failed: {}", errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
    return false;
  }
  hr = D3DCompile(kShaderSource, sizeof(kShaderSource) - 1, "nv12", nullptr, nullptr, "ps_main", "ps_4_0", 0,
                  0, &ps_blob, &errors);
  if (FAILED(hr)) {
    spdlog::error("PS compile failed: {}", errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
    return false;
  }
  if (FAILED(device_->CreateVertexShader(vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(), nullptr, &vs_)) ||
      FAILED(device_->CreatePixelShader(ps_blob->GetBufferPointer(), ps_blob->GetBufferSize(), nullptr, &ps_)))
    return false;
  // RGB pixel shader for the rotated VP output (rot_tex_); without it rotation needs the VP's own.
  ComPtr<ID3DBlob> rgb_blob;
  errors.Reset();
  hr = D3DCompile(kShaderSource, sizeof(kShaderSource) - 1, "rgb", nullptr, nullptr, "ps_rgb", "ps_4_0", 0, 0,
                  &rgb_blob, &errors);
  if (SUCCEEDED(hr))
    device_->CreatePixelShader(rgb_blob->GetBufferPointer(), rgb_blob->GetBufferSize(), nullptr, &ps_rgb_);
  else
    spdlog::warn("RGB PS compile failed: {}", errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
  D3D11_BUFFER_DESC cbd{};
  cbd.ByteWidth = 16;
  cbd.Usage = D3D11_USAGE_DYNAMIC;
  cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
  if (FAILED(device_->CreateBuffer(&cbd, nullptr, &cb_rot_))) return false;
  D3D11_SAMPLER_DESC smp{};
  smp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
  smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  smp.MaxLOD = D3D11_FLOAT32_MAX;
  return SUCCEEDED(device_->CreateSamplerState(&smp, &sampler_));
}

void VideoRenderer::CreateHwDeviceContext() {
  if (!video_device_) {
    spdlog::warn("No D3D11 video device: hardware decoding disabled");
    want_hw_ = false;
    return;
  }
  hw_device_ = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
  if (!hw_device_) return;
  auto* hwctx = reinterpret_cast<AVHWDeviceContext*>(hw_device_->data);
  auto* d3d = static_cast<AVD3D11VADeviceContext*>(hwctx->hwctx);
  d3d->device = device_.Get();
  device_->AddRef();  // released by FFmpeg when the device context is freed
  const int err = av_hwdevice_ctx_init(hw_device_);
  if (err < 0) {
    spdlog::warn("av_hwdevice_ctx_init(D3D11VA) failed: {}", AvErr(err));
    av_buffer_unref(&hw_device_);
    want_hw_ = false;
  }
}

void VideoRenderer::LockContext() {
  if (!hw_device_) return;
  auto* d3d = static_cast<AVD3D11VADeviceContext*>(reinterpret_cast<AVHWDeviceContext*>(hw_device_->data)->hwctx);
  d3d->lock(d3d->lock_ctx);
}

void VideoRenderer::UnlockContext() {
  if (!hw_device_) return;
  auto* d3d = static_cast<AVD3D11VADeviceContext*>(reinterpret_cast<AVHWDeviceContext*>(hw_device_->data)->hwctx);
  d3d->unlock(d3d->lock_ctx);
}

// ---- Sink interface (protocol threads) --------------------------------------------------------

void VideoRenderer::OnVideoCodec(bool h265) {
  std::lock_guard lock(stats_mu_);
  stats_.h265 = h265;
}

// Called on UxPlay's mirroring receive thread. It must return immediately: anything slow here
// stalls the TCP reader and makes the sender buffer (seconds of lag, then bursts). It only copies the
// packet into the input queue; decoding and presenting run on their own threads. Its duration and
// the gaps between packets are recorded for the periodic "Video timing" log.
void VideoRenderer::OnVideoFrame(const std::uint8_t* data, std::size_t size, std::int64_t pts_local_ns,
                                 std::int64_t ntp_local_ns, bool h265) {
  const std::int64_t t0 = sync::MediaClock::NowNs();
  Packet p;
  p.data.reserve(size + AV_INPUT_BUFFER_PADDING_SIZE);
  p.data.assign(data, data + size);
  p.data.resize(size + AV_INPUT_BUFFER_PADDING_SIZE, 0);
  p.pts_ns = pts_local_ns;
  p.h265 = h265;
  p.keyframe = IsKeyframe(data, size, h265);
  bool overflow = false;
  {
    std::lock_guard lock(in_mu_);
    if (in_q_.size() >= kMaxInputQueue) {
      in_q_.clear();  // decoder cannot keep up: restart from the next key frame
      reopen_requested_ = false;
      need_keyframe_ = true;
      overflow = true;
    }
    in_q_.push_back(std::move(p));
  }
  in_cv_.notify_one();
  if (overflow) spdlog::warn("Video input queue overflow; waiting for next key frame");

  const std::int64_t t1 = sync::MediaClock::NowNs();
  const std::int64_t lag = t0 - pts_local_ns;
  // Packets that arrive seconds after the Mac captured them mean the stream is held up before it
  // reaches this app (Wi-Fi throughput / retransmissions, or the sender): the picture can only be
  // as fresh as the newest packet. Say so instead of leaving a silently frozen screen.
  constexpr std::int64_t kBacklogWarnNs = 2'000'000'000;
  if (lag > kBacklogWarnNs && t0 >= next_backlog_warn_ns_) {
    next_backlog_warn_ns_ = t0 + 10'000'000'000LL;
    spdlog::warn("Video stream backlog: a frame arrived {:.1f} s after the Mac captured it. The data is delayed "
                 "before it reaches the receiver (Wi-Fi link or sender); every frame that arrives is shown",
                 lag / 1e9);
  }
  std::lock_guard lock(stats_mu_);
  ++stats_.received;
  stats_.streaming = true;
  TimingWindow& w = tw_;
  if (w.packets == 0 || lag < w.arrival_min) w.arrival_min = lag;
  if (w.packets == 0 || lag > w.arrival_max) w.arrival_max = lag;
  w.arrival_sum += lag;
  ++w.packets;
  w.bytes += size;
  if (ntp_local_ns > 0) {
    const std::int64_t ntp_lag = t0 - ntp_local_ns;
    if (w.ntp_count == 0 || ntp_lag < w.ntp_min) w.ntp_min = ntp_lag;
    if (w.ntp_count == 0 || ntp_lag > w.ntp_max) w.ntp_max = ntp_lag;
    w.ntp_sum += ntp_lag;
    ++w.ntp_count;
  }
  if (last_packet_ns_ != 0) w.max_packet_gap = std::max(w.max_packet_gap, t0 - last_packet_ns_);
  last_packet_ns_ = t0;
  w.cb_max = std::max(w.cb_max, t1 - t0);
  if (t1 - t0 > 2'000'000) ++w.cb_over_2ms;
}
void VideoRenderer::OnVideoFlush() {
  {
    std::lock_guard lock(in_mu_);
    in_q_.clear();
  }
  flush_pending_ = true;
  out_cv_.notify_all();
}

void VideoRenderer::OnVideoStop() {
  {
    std::lock_guard lock(in_mu_);
    in_q_.clear();
    reopen_requested_ = true;  // decoder state is stale for the next stream
  }
  flush_pending_ = true;
  idle_pending_ = true;
  out_cv_.notify_all();
  in_cv_.notify_all();
  std::lock_guard lock(stats_mu_);
  stats_.streaming = false;
}

void VideoRenderer::RequestHwDecode(bool enable) {
  if (enable && !hw_device_) {
    spdlog::warn("Hardware decoding is not available on this device");
    return;
  }
  want_hw_ = enable;
  spdlog::info("{} decoding requested; switching at the next key frame", enable ? "Hardware" : "Software");
}

void VideoRenderer::RequestOverlayRedraw() {
  overlay_redraw_ = true;
  out_cv_.notify_all();
}

void VideoRenderer::SetRotation(int degrees, bool rotate_to_fill) {
  const int r = ((degrees % 360) + 360) % 360 / 90 * 90;
  if (rotation_.exchange(r) == r && rotate_fill_.exchange(rotate_to_fill) == rotate_to_fill) return;
  rotate_fill_ = rotate_to_fill;
  RequestOverlayRedraw();  // re-presents the still picture with the new rotation
}

int VideoRenderer::EffectiveRotation(int frame_w, int frame_h) const {
  int r = rotation_.load();
  if (rotate_fill_.load() && frame_w != frame_h && back_w_ != back_h_) {
    const bool rotated_portrait = (r == 90 || r == 270) ? frame_w > frame_h : frame_h > frame_w;
    const bool window_portrait = back_h_ > back_w_;
    if (rotated_portrait != window_portrait) r = (r + 90) % 360;
  }
  return r;
}

void VideoRenderer::NotifyResize() {
  resize_pending_ = true;
  out_cv_.notify_all();
}

VideoStats VideoRenderer::stats() {
  std::lock_guard lock(stats_mu_);
  return stats_;
}

// ---- Decode thread ----------------------------------------------------------------------------

bool VideoRenderer::OpenDecoder(bool h265, bool hw) {
  CloseDecoder();
  const AVCodec* codec = avcodec_find_decoder(h265 ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264);
  if (!codec) {
    spdlog::error("FFmpeg has no {} decoder", h265 ? "HEVC" : "H.264");
    return false;
  }
  dec_ = avcodec_alloc_context3(codec);
  dec_->flags |= AV_CODEC_FLAG_LOW_DELAY;
  dec_->pkt_timebase = AVRational{1, 1000000};
  if (hw && hw_device_) {
    dec_->hw_device_ctx = av_buffer_ref(hw_device_);
    dec_->get_format = GetHwFormat;
    dec_->extra_hw_frames = kExtraHwFrames;
    dec_->thread_count = 1;
  } else {
    hw = false;
    dec_->thread_count = 0;
    dec_->thread_type = FF_THREAD_SLICE;  // frame threading would add latency
  }
  const int err = avcodec_open2(dec_, codec, nullptr);
  if (err < 0) {
    spdlog::error("avcodec_open2({}, {}) failed: {}", codec->name, hw ? "D3D11VA" : "software", AvErr(err));
    avcodec_free_context(&dec_);
    return false;
  }
  dec_h265_ = h265;
  dec_hw_ = hw;
  consecutive_decode_errors_ = 0;
  spdlog::info("Video decoder opened: {} ({})", h265 ? "HEVC" : "H.264", hw ? "D3D11VA hardware" : "software");
  std::lock_guard lock(stats_mu_);
  stats_.hw_active = hw;
  stats_.h265 = h265;
  return true;
}

void VideoRenderer::CloseDecoder() {
  if (dec_) avcodec_free_context(&dec_);
}

void VideoRenderer::DecodeLoop() {
  while (running_) {
    Packet pkt;
    bool reopen = false;
    {
      std::unique_lock lock(in_mu_);
      in_cv_.wait_for(lock, std::chrono::milliseconds(100), [&] { return !running_ || !in_q_.empty(); });
      if (!running_) break;
      if (in_q_.empty()) continue;
      pkt = std::move(in_q_.front());
      in_q_.pop_front();
      reopen = reopen_requested_.exchange(false);
    }
    // Closing a hardware decoder can take a while; never do it while holding in_mu_, which the
    // network receive thread needs to enqueue the next packet.
    if (reopen) {
      CloseDecoder();
      need_keyframe_ = true;
    }
    DecodePacket(pkt);
  }
}

void VideoRenderer::DecodePacket(Packet& pkt) {
  const bool hw_wanted = want_hw_.load() && hw_device_ != nullptr;
  if (pkt.keyframe && (!dec_ || dec_h265_ != pkt.h265 || dec_hw_ != hw_wanted)) {
    if (!OpenDecoder(pkt.h265, hw_wanted) && hw_wanted) {
      spdlog::warn("Falling back to software decoding");
      OpenDecoder(pkt.h265, false);
    }
    need_keyframe_ = false;
  }
  if (!dec_ || need_keyframe_) {
    if (pkt.keyframe && dec_) need_keyframe_ = false;
    else return;  // wait for SPS/PPS + IDR
  }

  pkt_->data = pkt.data.data();
  pkt_->size = static_cast<int>(pkt.data.size() - AV_INPUT_BUFFER_PADDING_SIZE);
  pkt_->pts = pkt.pts_ns / 1000;
  pkt_->dts = pkt_->pts;
  int err = avcodec_send_packet(dec_, pkt_);
  av_packet_unref(pkt_);
  if (err < 0 && err != AVERROR(EAGAIN)) {
    {
      std::lock_guard lock(stats_mu_);
      ++stats_.decode_errors;
    }
    if (++consecutive_decode_errors_ >= 10) {
      spdlog::warn("Repeated decode errors ({}); reopening decoder{}", AvErr(err),
                   dec_hw_ ? " in software mode" : "");
      if (dec_hw_) want_hw_ = false;
      CloseDecoder();
      need_keyframe_ = true;
    }
    return;
  }
  consecutive_decode_errors_ = 0;

  while (true) {
    AVFrame* frame = av_frame_alloc();
    err = avcodec_receive_frame(dec_, frame);
    if (err < 0) {
      av_frame_free(&frame);
      break;
    }
    Decoded d;
    d.frame = frame;
    d.pts_ns = frame->pts != AV_NOPTS_VALUE ? frame->pts * 1000 : pkt.pts_ns;
    d.ready_ns = sync::MediaClock::NowNs();
    {
      std::lock_guard lock(stats_mu_);
      ++stats_.decoded;
      stats_.width = frame->width;
      stats_.height = frame->height;
    }
    {
      std::lock_guard lock(out_mu_);
      while (out_q_.size() >= kMaxDecodedQueue) {
        av_frame_free(&out_q_.front().frame);
        out_q_.pop_front();
        std::lock_guard s(stats_mu_);
        ++stats_.dropped_late;
      }
      out_q_.push_back(d);
      // Availability-lag window for the adaptive video offset (see RenderLoop).
      const std::int64_t lag = d.ready_ns - (d.pts_ns + static_cast<std::int64_t>(latency_ms_.load()) * 1000000);
      lag_window_.emplace_back(d.ready_ns, lag);
      while (d.ready_ns - lag_window_.front().first > 2'000'000'000LL) lag_window_.pop_front();
    }
    out_cv_.notify_one();
  }
}

// ---- Render thread ----------------------------------------------------------------------------

void VideoRenderer::ClearDecodedQueue() {
  std::lock_guard lock(out_mu_);
  for (auto& d : out_q_) av_frame_free(&d.frame);
  out_q_.clear();
}

// Scheduling (video_sync = true):
//   target(frame) = pts + latency + video_offset
//   video_offset  = smallest availability lag (ready - (pts + latency)) of the frames decoded in the
//                   last 2 s, never below 0 (unless the timeline jumped far ahead, see below).
// The fastest recent frame is therefore shown the moment it is decoded, slower ones are shown
// immediately (late), and the offset falls back by itself as soon as the network recovers. It never
// grows without bound, and frames are never held back for more than the current jitter.
// Late frames are dropped only when a newer frame is already due ("newest due frame wins"); the
// only frame in the queue is always shown, and a frame is always shown once the screen has not
// been updated for 100 ms.
//
// video_sync = false: no PTS wait and no lateness logic; every decoded frame is shown at once
// (older queued frames are skipped) with Present(0).
void VideoRenderer::RenderLoop() {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  constexpr std::int64_t kMaxPresentGapNs = 100'000'000;
  if (!opts_.video_sync) spdlog::info("Video: direct present mode (video_sync=false): no PTS wait, Present(0)");
  while (running_) {
    if (resize_pending_.exchange(false)) HandleResize();
    if (flush_pending_.exchange(false)) {
      ClearDecodedQueue();
      ResetVideoTiming();
    }
    if (idle_pending_.exchange(false)) {
      ReleaseLastFrame();
      ClearAndPresentIdle();
    }
    MaybeLogTiming(sync::MediaClock::NowNs());
    const std::int64_t latency_ns = static_cast<std::int64_t>(latency_ms_.load()) * 1000000;
    const std::int64_t late_ns = static_cast<std::int64_t>(late_drop_ms_.load()) * 1000000;

    // Overlay (settings panel / HUD): while it is shown and no video frame refreshes the screen
    // (static mirrored screen, no session), re-present the current picture with the overlay:
    // ~60 Hz while the panel is open, 4 Hz for the HUD alone. While video plays, every video
    // Present already carries the overlay, so this adds nothing. Hiding it redraws once.
    // With no picture at all (before the first frame / after a session) the idle screen counts as
    // shown: it is redrawn at 4 Hz for its status lines and right away on input.
    const bool ov_visible =
        overlay_ && (overlay_->OverlayVisible() || (!last_frame_ && overlay_->OverlayIdleScreen()));
    const bool ov_interactive = ov_visible && overlay_->OverlayInteractive();
    const std::int64_t ov_period = ov_interactive ? 16'000'000 : 250'000'000;
    {
      const std::int64_t now = sync::MediaClock::NowNs();
      const bool requested = overlay_redraw_.exchange(false);
      if ((ov_visible && now - last_any_present_ns_ >= ov_period) ||
          (requested && now - last_any_present_ns_ >= 8'000'000) || (overlay_was_visible_ && !ov_visible)) {
        RedrawStill();
      } else if (requested) {
        overlay_redraw_ = true;  // a frame was presented < 8 ms ago; retry on the next pass
      }
      overlay_was_visible_ = ov_visible;
    }
    const auto idle_wait = std::chrono::milliseconds(ov_visible ? (ov_interactive ? 8 : 50) : 50);

    AVFrame* to_show = nullptr;
    std::int64_t ready_ns = 0;
    std::uint64_t skipped = 0;
    bool forced = false;
    {
      std::unique_lock lock(out_mu_);
      if (out_q_.empty()) {
        out_cv_.wait_for(lock, idle_wait);
        continue;
      }
      const std::int64_t now = sync::MediaClock::NowNs();
      if (opts_.video_sync) {
        UpdateVideoOffset();
        const std::int64_t lateness = now - (out_q_.front().pts_ns + latency_ns + video_adj_ns_);
        const bool stale_screen = last_present_ns_ == 0 || now - last_present_ns_ >= kMaxPresentGapNs;
        if (lateness < -1000000 && !stale_screen) {
          // Early: wait (woken by new frames, resizes and flushes), at most 20 ms per step.
          out_cv_.wait_for(lock, std::chrono::nanoseconds(std::min<std::int64_t>(-lateness, ov_interactive ? 8000000 : 20000000)));
          continue;
        }
        // Due, late, or the screen is stale: skip older frames whose successor is already due.
        while (out_q_.size() > 1 && now >= out_q_[1].pts_ns + latency_ns + video_adj_ns_) {
          av_frame_free(&out_q_.front().frame);
          out_q_.pop_front();
          ++skipped;
        }
        forced = lateness > late_ns;  // early frames shown on a stale screen are not "late"
      } else {
        while (out_q_.size() > 1) {
          av_frame_free(&out_q_.front().frame);
          out_q_.pop_front();
          ++skipped;
        }
      }
      to_show = out_q_.front().frame;
      ready_ns = out_q_.front().ready_ns;
      out_q_.pop_front();
    }
    if (skipped || forced) {
      std::lock_guard s(stats_mu_);
      stats_.dropped_late += skipped;
      if (forced) ++stats_.forced_presents;
    }
    PresentFrame(to_show, true);
    last_present_ns_ = sync::MediaClock::NowNs();
    {
      std::lock_guard s(stats_mu_);
      ++tw_.frames;
      tw_.queue_wait_max = std::max(tw_.queue_wait_max, last_present_ns_ - ready_ns);
    }
    KeepAsLastFrame(to_show);
  }
  if (overlay_) {
    LockContext();
    overlay_->OverlayShutdown();
    UnlockContext();
  }
  CoUninitialize();
}

// Called with out_mu_ held.
void VideoRenderer::UpdateVideoOffset() {
  if (lag_window_.empty()) return;
  std::int64_t min_lag = lag_window_.front().second;
  for (const auto& e : lag_window_) min_lag = std::min(min_lag, e.second);
  // Normally the offset only absorbs extra delay (>= 0). If every recent frame is available far
  // ahead of its schedule, the sender timeline jumped forward: follow it instead of holding frames.
  constexpr std::int64_t kTimelineJumpNs = 1'000'000'000;
  const std::int64_t adj = min_lag < -kTimelineJumpNs ? min_lag : std::max<std::int64_t>(0, min_lag);
  if (adj == video_adj_ns_) return;
  video_adj_ns_ = adj;
  PublishAvDelay();
}

// Lip sync: audio follows the video offset when it is small, with hysteresis so audio does not
// re-sync (insert silence / skip) on every few-ms change of the video offset.
void VideoRenderer::PublishAvDelay() {
  if (std::llabs(video_adj_ns_ - published_av_delay_ns_) > 40'000'000 ||
      (video_adj_ns_ == 0 && published_av_delay_ns_ != 0)) {
    published_av_delay_ns_ = video_adj_ns_;
    clock_->SetAvExtraDelay(video_adj_ns_);
  }
  std::lock_guard s(stats_mu_);
  stats_.video_adj_ms = video_adj_ns_ / 1e6;
}

void VideoRenderer::ResetVideoTiming() {
  {
    std::lock_guard lock(out_mu_);
    lag_window_.clear();
  }
  video_adj_ns_ = 0;
  published_av_delay_ns_ = 0;
  last_present_ns_ = 0;
  if (clock_) clock_->SetAvExtraDelay(0);
  std::lock_guard s(stats_mu_);
  stats_.video_adj_ms = 0;
}

// Render thread, no locks held on entry.
void VideoRenderer::MaybeLogTiming(std::int64_t now) {
  if (now < next_timing_log_ns_) return;
  const bool first = next_timing_log_ns_ == 0;
  next_timing_log_ns_ = now + 10'000'000'000LL;
  if (first) return;
  TimingWindow w;
  VideoStats st;
  {
    std::lock_guard s(stats_mu_);
    w = tw_;
    st = stats_;
    tw_ = TimingWindow{};
  }
  if (w.packets == 0) return;
  const auto ms = [](std::int64_t ns) { return ns / 1e6; };
  spdlog::info(
      "Video timing (10 s): {} packets ({:.2f} Mbit/s received), {} frames shown | arrival lag vs media clock "
      "min/avg/max {:.1f}/{:.1f}/{:.1f} ms | vs UxPlay NTP {} | longest packet gap {:.1f} ms | receive callback max "
      "{:.2f} ms ({} > 2 ms) | decode-to-present max {:.1f} ms | video offset {:+.1f} ms | totals: "
      "forced {} skipped {} | clock steps {} (last {:+.1f} ms)",
      w.packets, static_cast<double>(w.bytes) * 8.0 / 10e6, w.frames, ms(w.arrival_min), ms(w.arrival_sum) / static_cast<double>(w.packets), ms(w.arrival_max),
      w.ntp_count ? fmt::format("{:.1f}/{:.1f}/{:.1f} ms", ms(w.ntp_min),
                                ms(w.ntp_sum) / static_cast<double>(w.ntp_count), ms(w.ntp_max))
                  : std::string("n/a"),
      ms(w.max_packet_gap), ms(w.cb_max), w.cb_over_2ms, ms(w.queue_wait_max), st.video_adj_ms,
      st.forced_presents, st.dropped_late, clock_->steps(), ms(clock_->last_step_ns()));
}

void VideoRenderer::KeepAsLastFrame(AVFrame* frame) {
  if (last_frame_ && last_frame_ != frame) av_frame_free(&last_frame_);
  last_frame_ = frame;
}

void VideoRenderer::ReleaseLastFrame() {
  if (last_frame_) av_frame_free(&last_frame_);
  std::lock_guard lock(stats_mu_);
  stats_.picture = false;
}

void VideoRenderer::HandleResize() {
  RECT rc{};
  GetClientRect(hwnd_, &rc);
  const int w = rc.right - rc.left;
  const int h = rc.bottom - rc.top;
  if (w <= 0 || h <= 0) return;                  // minimized: keep the current buffers
  if (rtv_ && w == back_w_ && h == back_h_) return;  // coalesced WM_SIZE with no change

  // Only the swap-chain-bound views are rebuilt. The Video Processor, its enumerator and the
  // cached input views stay valid across a resize (they do not reference the back buffer).
  LockContext();
  rtv_.Reset();
  vp_output_view_.Reset();
  context_->OMSetRenderTargets(0, nullptr, nullptr);
  context_->Flush();
  HRESULT hr = swap_chain_->ResizeBuffers(0, static_cast<UINT>(w), static_cast<UINT>(h), DXGI_FORMAT_UNKNOWN,
                                          tearing_supported_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
  if (FAILED(hr)) spdlog::error("ResizeBuffers failed (0x{:08x})", static_cast<unsigned>(hr));
  ComPtr<ID3D11Texture2D> back;
  if (SUCCEEDED(swap_chain_->GetBuffer(0, IID_PPV_ARGS(&back)))) device_->CreateRenderTargetView(back.Get(), nullptr, &rtv_);
  UnlockContext();
  back_w_ = w;
  back_h_ = h;

  // Re-present the last decoded frame right away instead of waiting for the sender's next frame
  // (macOS sends nothing while the mirrored screen is static).
  if (last_frame_) {
    if (!PresentFrame(last_frame_, false)) ClearAndPresentIdle();
  } else {
    ClearAndPresentIdle();
  }
}

RECT VideoRenderer::LetterboxRect(int src_w, int src_h) const {
  RECT r{0, 0, back_w_, back_h_};
  if (src_w <= 0 || src_h <= 0 || back_w_ <= 0 || back_h_ <= 0) return r;
  const double s = std::min(static_cast<double>(back_w_) / src_w, static_cast<double>(back_h_) / src_h);
  const int w = static_cast<int>(src_w * s + 0.5), h = static_cast<int>(src_h * s + 0.5);
  r.left = (back_w_ - w) / 2;
  r.top = (back_h_ - h) / 2;
  r.right = r.left + w;
  r.bottom = r.top + h;
  return r;
}

bool VideoRenderer::PresentFrame(AVFrame* frame, bool count_stats) {
  if (!frame || !rtv_) return false;
  // Letterbox of the picture as it appears on screen (rotated size for 90/270).
  const int rot = EffectiveRotation(frame->width, frame->height);
  const bool swap = rot == 90 || rot == 270;
  const RECT dst = LetterboxRect(swap ? frame->height : frame->width, swap ? frame->width : frame->height);
  if (rot != last_rotation_logged_) {
    spdlog::info("Picture rotation {} deg ({}x{} frame in a {}x{} window)", rot, frame->width, frame->height,
                 back_w_, back_h_);
    last_rotation_logged_ = rot;
  }
  bool ok = false;
  bool used_vp = false;
  if (frame->format == AV_PIX_FMT_D3D11 && !vp_broken_ && video_device_) {
    LockContext();
    ok = used_vp = RenderWithVideoProcessor(frame, dst, rot);
    UnlockContext();
  }
  if (!ok && shader_ready_) ok = RenderWithShader(frame, dst, rot);
  if (!ok) return false;
  RenderOverlay(false);
  Present();
  std::lock_guard lock(stats_mu_);
  if (count_stats) ++stats_.presented;
  stats_.vp_path = used_vp;
  stats_.picture = true;
  stats_.rotation = rot;
  stats_.vp_rotation = used_vp && rot != 0 && vp_can_rotate_;
  return true;
}

bool VideoRenderer::RenderWithVideoProcessor(AVFrame* frame, const RECT& dst, int rotation) {
  auto* tex = reinterpret_cast<ID3D11Texture2D*>(frame->data[0]);
  const int index = static_cast<int>(reinterpret_cast<intptr_t>(frame->data[1]));
  if (!tex) return false;
  D3D11_TEXTURE2D_DESC td{};
  tex->GetDesc(&td);

  // The processor/enumerator are recreated only when the decoded size changes. A window resize
  // only drops vp_output_view_ (HandleResize), which is rebuilt below against the new back buffer.
  if (vp_ && !vp_output_view_) {
    ComPtr<ID3D11Texture2D> back;
    HRESULT hr = swap_chain_->GetBuffer(0, IID_PPV_ARGS(&back));
    if (SUCCEEDED(hr)) {
      D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC od{};
      od.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
      hr = video_device_->CreateVideoProcessorOutputView(back.Get(), vp_enum_.Get(), &od, &vp_output_view_);
    }
    if (FAILED(hr)) {
      spdlog::debug("Output view on the existing Video Processor failed (0x{:08x}); recreating it",
                    static_cast<unsigned>(hr));
      vp_.Reset();  // fall through to a full re-creation below
    } else {
      vp_out_w_ = back_w_;
      vp_out_h_ = back_h_;
    }
  }
  if (!vp_ || vp_in_w_ != frame->width || vp_in_h_ != frame->height) {
    vp_inputs_.clear();
    vp_output_view_.Reset();
    vp_.Reset();
    vp_enum_.Reset();
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd{};
    cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    cd.InputFrameRate = {60, 1};
    cd.InputWidth = static_cast<UINT>(frame->width);
    cd.InputHeight = static_cast<UINT>(frame->height);
    cd.OutputFrameRate = {60, 1};
    cd.OutputWidth = static_cast<UINT>(back_w_);
    cd.OutputHeight = static_cast<UINT>(back_h_);
    cd.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
    HRESULT hr = video_device_->CreateVideoProcessorEnumerator(&cd, &vp_enum_);
    UINT in_flags = 0, out_flags = 0;
    if (SUCCEEDED(hr)) hr = vp_enum_->CheckVideoProcessorFormat(td.Format, &in_flags);
    if (SUCCEEDED(hr)) hr = vp_enum_->CheckVideoProcessorFormat(DXGI_FORMAT_B8G8R8A8_UNORM, &out_flags);
    if (SUCCEEDED(hr) && (!(in_flags & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT) ||
                          !(out_flags & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT)))
      hr = E_NOTIMPL;
    if (SUCCEEDED(hr)) hr = video_device_->CreateVideoProcessor(vp_enum_.Get(), 0, &vp_);
    ComPtr<ID3D11Texture2D> back;
    if (SUCCEEDED(hr)) hr = swap_chain_->GetBuffer(0, IID_PPV_ARGS(&back));
    if (SUCCEEDED(hr)) {
      D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC od{};
      od.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
      hr = video_device_->CreateVideoProcessorOutputView(back.Get(), vp_enum_.Get(), &od, &vp_output_view_);
    }
    if (FAILED(hr)) {
      spdlog::warn("D3D11 Video Processor unavailable (0x{:08x}, input format {}); using shader path",
                   static_cast<unsigned>(hr), static_cast<int>(td.Format));
      vp_broken_ = true;
      vp_.Reset();
      vp_enum_.Reset();
      return false;
    }
    vp_in_w_ = frame->width;
    vp_in_h_ = frame->height;
    vp_out_w_ = back_w_;
    vp_out_h_ = back_h_;
    D3D11_VIDEO_PROCESSOR_CAPS caps{};
    vp_can_rotate_ = SUCCEEDED(vp_enum_->GetVideoProcessorCaps(&caps)) &&
                     (caps.FeatureCaps & D3D11_VIDEO_PROCESSOR_FEATURE_CAPS_ROTATION) != 0;
    // The intermediate texture's output view belongs to the old enumerator.
    rot_view_.Reset();
    rot_srv_.Reset();
    rot_tex_.Reset();
    rot_w_ = rot_h_ = 0;
    spdlog::info("D3D11 Video Processor ready: {}x{} -> {}x{} (zero-copy), rotation {}", vp_in_w_, vp_in_h_,
                 vp_out_w_, vp_out_h_, vp_can_rotate_ ? "by the VP" : "by VP + shader (GPU only)");
  }

  auto key = std::make_pair(tex, index);
  auto it = vp_inputs_.find(key);
  if (it == vp_inputs_.end()) {
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC id{};
    id.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    id.Texture2D.ArraySlice = static_cast<UINT>(index);
    ComPtr<ID3D11VideoProcessorInputView> view;
    HRESULT hr = video_device_->CreateVideoProcessorInputView(tex, vp_enum_.Get(), &id, &view);
    if (FAILED(hr)) {
      spdlog::warn("CreateVideoProcessorInputView failed (0x{:08x}); using shader path", static_cast<unsigned>(hr));
      vp_broken_ = true;
      return false;
    }
    if (vp_inputs_.size() > 64) vp_inputs_.clear();
    it = vp_inputs_.emplace(key, view).first;
  }

  // Rotation (MVP 5): the VP rotates by itself when it can (straight into the back buffer).
  // Otherwise it converts the decoder texture into rot_tex_ (same size, BGRA) and DrawQuad draws
  // that rotated: one GPU copy, still no CPU transfer.
  const bool via_tex = rotation != 0 && !vp_can_rotate_;
  if (via_tex) {
    if (!ps_rgb_ || !cb_rot_) return false;  // shader path (not marked broken)
    if (!rot_tex_ || rot_w_ != frame->width || rot_h_ != frame->height) {
      rot_view_.Reset();
      rot_srv_.Reset();
      rot_tex_.Reset();
      D3D11_TEXTURE2D_DESC d{};
      d.Width = static_cast<UINT>(frame->width);
      d.Height = static_cast<UINT>(frame->height);
      d.MipLevels = 1;
      d.ArraySize = 1;
      d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
      d.SampleDesc.Count = 1;
      d.Usage = D3D11_USAGE_DEFAULT;
      d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
      HRESULT hr = device_->CreateTexture2D(&d, nullptr, &rot_tex_);
      if (SUCCEEDED(hr)) hr = device_->CreateShaderResourceView(rot_tex_.Get(), nullptr, &rot_srv_);
      if (SUCCEEDED(hr)) {
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC od{};
        od.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        hr = video_device_->CreateVideoProcessorOutputView(rot_tex_.Get(), vp_enum_.Get(), &od, &rot_view_);
      }
      if (FAILED(hr)) {
        spdlog::warn("Rotation texture failed (0x{:08x}); rotating on the shader path", static_cast<unsigned>(hr));
        rot_view_.Reset();
        rot_srv_.Reset();
        rot_tex_.Reset();
        return false;
      }
      rot_w_ = frame->width;
      rot_h_ = frame->height;
    }
  }

  const RECT src{0, 0, frame->width, frame->height};
  const RECT full{0, 0, back_w_, back_h_};
  const RECT& out_dst = via_tex ? src : dst;
  const RECT& out_full = via_tex ? src : full;
  video_context_->VideoProcessorSetStreamFrameFormat(vp_.Get(), 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
  video_context_->VideoProcessorSetStreamSourceRect(vp_.Get(), 0, TRUE, &src);
  video_context_->VideoProcessorSetStreamDestRect(vp_.Get(), 0, TRUE, &out_dst);
  video_context_->VideoProcessorSetOutputTargetRect(vp_.Get(), TRUE, &out_full);
  if (vp_can_rotate_) {
    const D3D11_VIDEO_PROCESSOR_ROTATION r = rotation == 90    ? D3D11_VIDEO_PROCESSOR_ROTATION_90
                                             : rotation == 180 ? D3D11_VIDEO_PROCESSOR_ROTATION_180
                                             : rotation == 270 ? D3D11_VIDEO_PROCESSOR_ROTATION_270
                                                               : D3D11_VIDEO_PROCESSOR_ROTATION_IDENTITY;
    video_context_->VideoProcessorSetStreamRotation(vp_.Get(), 0, rotation != 0, r);
  }
  D3D11_VIDEO_COLOR bg{};
  bg.RGBA.A = 1.0f;
  video_context_->VideoProcessorSetOutputBackgroundColor(vp_.Get(), FALSE, &bg);
  D3D11_VIDEO_PROCESSOR_COLOR_SPACE in_cs{};
  in_cs.YCbCr_Matrix = (frame->colorspace == AVCOL_SPC_BT470BG || frame->colorspace == AVCOL_SPC_SMPTE170M) ? 0 : 1;
  in_cs.Nominal_Range = frame->color_range == AVCOL_RANGE_JPEG ? D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255
                                                               : D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
  video_context_->VideoProcessorSetStreamColorSpace(vp_.Get(), 0, &in_cs);
  D3D11_VIDEO_PROCESSOR_COLOR_SPACE out_cs{};
  video_context_->VideoProcessorSetOutputColorSpace(vp_.Get(), &out_cs);

  D3D11_VIDEO_PROCESSOR_STREAM stream{};
  stream.Enable = TRUE;
  stream.pInputSurface = it->second.Get();
  HRESULT hr = video_context_->VideoProcessorBlt(vp_.Get(), via_tex ? rot_view_.Get() : vp_output_view_.Get(), 0,
                                                 1, &stream);
  if (FAILED(hr)) {
    spdlog::warn("VideoProcessorBlt failed (0x{:08x}); using shader path", static_cast<unsigned>(hr));
    vp_broken_ = true;
    return false;
  }
  if (via_tex) {
    const float black[4] = {0, 0, 0, 1};
    context_->ClearRenderTargetView(rtv_.Get(), black);
    ID3D11ShaderResourceView* srv = rot_srv_.Get();
    DrawQuad(ps_rgb_.Get(), &srv, 1, 2, dst, rotation);
  }
  return true;
}

bool VideoRenderer::RenderWithShader(AVFrame* frame, const RECT& dst, int rotation) {
  AVFrame* src = frame;
  if (frame->format == AV_PIX_FMT_D3D11) {
    av_frame_unref(sw_frame_);
    const int err = av_hwframe_transfer_data(sw_frame_, frame, 0);
    if (err < 0) {
      spdlog::warn("av_hwframe_transfer_data failed: {}", AvErr(err));
      return false;
    }
    src = sw_frame_;
  }
  if (src->format != AV_PIX_FMT_NV12) {
    if (nv12_frame_->width != src->width || nv12_frame_->height != src->height) {
      av_frame_unref(nv12_frame_);
      nv12_frame_->format = AV_PIX_FMT_NV12;
      nv12_frame_->width = src->width;
      nv12_frame_->height = src->height;
      if (av_frame_get_buffer(nv12_frame_, 32) < 0) return false;
    }
    sws_ = sws_getCachedContext(sws_, src->width, src->height, static_cast<AVPixelFormat>(src->format), src->width,
                                src->height, AV_PIX_FMT_NV12, SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (!sws_) return false;
    sws_scale(sws_, src->data, src->linesize, 0, src->height, nv12_frame_->data, nv12_frame_->linesize);
    src = nv12_frame_;
  }

  const int w = src->width, h = src->height;
  if (!tex_y_ || tex_w_ != w || tex_h_ != h) {
    tex_y_.Reset();
    tex_uv_.Reset();
    srv_y_.Reset();
    srv_uv_.Reset();
    D3D11_TEXTURE2D_DESC d{};
    d.Width = static_cast<UINT>(w);
    d.Height = static_cast<UINT>(h);
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = DXGI_FORMAT_R8_UNORM;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DYNAMIC;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device_->CreateTexture2D(&d, nullptr, &tex_y_))) return false;
    d.Width = static_cast<UINT>((w + 1) / 2);
    d.Height = static_cast<UINT>((h + 1) / 2);
    d.Format = DXGI_FORMAT_R8G8_UNORM;
    if (FAILED(device_->CreateTexture2D(&d, nullptr, &tex_uv_))) return false;
    device_->CreateShaderResourceView(tex_y_.Get(), nullptr, &srv_y_);
    device_->CreateShaderResourceView(tex_uv_.Get(), nullptr, &srv_uv_);
    tex_w_ = w;
    tex_h_ = h;
  }

  LockContext();
  auto upload = [&](ID3D11Texture2D* t, const std::uint8_t* data, int linesize, int rows, int bytes) {
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(context_->Map(t, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    for (int y = 0; y < rows; ++y)
      std::memcpy(static_cast<std::uint8_t*>(m.pData) + static_cast<size_t>(y) * m.RowPitch,
                  data + static_cast<size_t>(y) * linesize, static_cast<size_t>(bytes));
    context_->Unmap(t, 0);
  };
  upload(tex_y_.Get(), src->data[0], src->linesize[0], h, w);
  upload(tex_uv_.Get(), src->data[1], src->linesize[1], (h + 1) / 2, ((w + 1) / 2) * 2);

  const float black[4] = {0, 0, 0, 1};
  context_->ClearRenderTargetView(rtv_.Get(), black);
  ID3D11ShaderResourceView* srvs[2] = {srv_y_.Get(), srv_uv_.Get()};
  DrawQuad(ps_.Get(), srvs, 2, 0, dst, rotation);
  UnlockContext();
  return true;
}

// Caller holds the context lock. Every piece of pipeline state is set here because the overlay
// (Dear ImGui) changes it between frames, constant buffer slot 0 included.
void VideoRenderer::DrawQuad(ID3D11PixelShader* ps, ID3D11ShaderResourceView* const* srvs, UINT count, UINT slot,
                             const RECT& dst, int rotation) {
  if (cb_rot_value_ != rotation) {
    D3D11_MAPPED_SUBRESOURCE m{};
    if (SUCCEEDED(context_->Map(cb_rot_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
      const std::uint32_t v[4] = {static_cast<std::uint32_t>(rotation), 0, 0, 0};
      std::memcpy(m.pData, v, sizeof(v));
      context_->Unmap(cb_rot_.Get(), 0);
      cb_rot_value_ = rotation;
    }
  }
  context_->OMSetRenderTargets(1, rtv_.GetAddressOf(), nullptr);
  D3D11_VIEWPORT vp{};
  vp.TopLeftX = static_cast<float>(dst.left);
  vp.TopLeftY = static_cast<float>(dst.top);
  vp.Width = static_cast<float>(dst.right - dst.left);
  vp.Height = static_cast<float>(dst.bottom - dst.top);
  vp.MaxDepth = 1.0f;
  context_->RSSetViewports(1, &vp);
  context_->RSSetState(nullptr);
  context_->OMSetBlendState(nullptr, nullptr, 0xffffffff);
  context_->OMSetDepthStencilState(nullptr, 0);
  context_->IASetInputLayout(nullptr);
  context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  context_->VSSetShader(vs_.Get(), nullptr, 0);
  context_->VSSetConstantBuffers(0, 1, cb_rot_.GetAddressOf());
  context_->PSSetShader(ps, nullptr, 0);
  context_->PSSetShaderResources(slot, count, srvs);
  context_->PSSetSamplers(0, 1, sampler_.GetAddressOf());
  context_->Draw(3, 0);
  ID3D11ShaderResourceView* nulls[2] = {nullptr, nullptr};
  context_->PSSetShaderResources(slot, count, nulls);
}

void VideoRenderer::ClearAndPresentIdle() {
  if (!rtv_) return;
  LockContext();
  const float idle[4] = {0.086f, 0.094f, 0.114f, 1.0f};  // #16181D, the idle screen background
  context_->ClearRenderTargetView(rtv_.Get(), idle);
  UnlockContext();
  // No decoded picture to show: the overlay may draw its idle (home) screen on this background.
  RenderOverlay(last_frame_ == nullptr);
  Present();
}

// Re-presents the current picture (last frame or idle background); the overlay is drawn on top.
void VideoRenderer::RedrawStill() {
  if (!last_frame_ || !PresentFrame(last_frame_, false)) ClearAndPresentIdle();
}

void VideoRenderer::RenderOverlay(bool idle) {
  // Video frames pass idle=false: with the panel and HUD hidden this returns at once, so the
  // zero-copy present path does no overlay work at all.
  if (!overlay_ || !rtv_) return;
  const bool idle_screen = idle && overlay_->OverlayIdleScreen();
  if (!idle && overlay_idle_drawn_) {  // first picture after the idle screen: stop its mouse input
    overlay_->OverlayIdleHidden();
    overlay_idle_drawn_ = false;
  }
  if (!overlay_->OverlayVisible() && !idle_screen) return;
  overlay_idle_drawn_ = idle_screen;
  LockContext();
  overlay_->OverlayRender(device_.Get(), context_.Get(), rtv_.Get(), back_w_, back_h_, idle);
  UnlockContext();
}

void VideoRenderer::Present() {
  // Direct mode (video_sync=false) never waits for vblank: Present(0), tearing allowed if supported.
  const bool wait_vblank = vsync_.load() && opts_.video_sync;
  const bool tear = !wait_vblank && tearing_supported_;
  const HRESULT hr = swap_chain_->Present(wait_vblank ? 1 : 0, tear ? DXGI_PRESENT_ALLOW_TEARING : 0);
  last_any_present_ns_ = sync::MediaClock::NowNs();
  if (FAILED(hr) && hr != DXGI_STATUS_OCCLUDED) spdlog::warn("Present failed (0x{:08x})", static_cast<unsigned>(hr));
}

}  // namespace mar::video
