#include "audio/audio_player.h"

#include <avrt.h>
#include <ksmedia.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include <spdlog/spdlog.h>

#include "common/strings.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
}

using Microsoft::WRL::ComPtr;

namespace mar::audio {
namespace {

// Decoder configuration for the formats AirPlay senders use (public values, see UxPlay
// renderers/audio_renderer.c): ALAC magic cookie 44100/16/2 spf 352, AAC-LC and AAC-ELD
// AudioSpecificConfig 44100/2.
const std::uint8_t kAlacCookie[36] = {0x00, 0x00, 0x00, 0x24, 0x61, 0x6c, 0x61, 0x63, 0x00, 0x00, 0x00, 0x00,
                                      0x00, 0x00, 0x01, 0x60, 0x00, 0x10, 0x28, 0x0a, 0x0e, 0x02, 0x00, 0xff,
                                      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xac, 0x44};
const std::uint8_t kAacLcConfig[2] = {0x12, 0x10};
const std::uint8_t kAacEldConfig[4] = {0xf8, 0xe8, 0x50, 0x00};

constexpr std::size_t kMaxQueuedSamples = static_cast<std::size_t>(AudioPlayer::kSampleRate) * 2 * 3;  // 3 s
constexpr std::int64_t kSyncToleranceNs = 15'000'000;  // 15 ms

const char* CodecName(std::uint8_t ct) {
  switch (ct) {
    case 1: return "PCM";
    case 2: return "ALAC";
    case 4: return "AAC-LC";
    case 8: return "AAC-ELD";
    default: return "unknown";
  }
}

std::int64_t FramesToNs(std::int64_t frames) { return frames * 1'000'000'000LL / AudioPlayer::kSampleRate; }
std::int64_t NsToFrames(std::int64_t ns) { return ns * AudioPlayer::kSampleRate / 1'000'000'000LL; }

}  // namespace

AudioPlayer::AudioPlayer() = default;
AudioPlayer::~AudioPlayer() { Shutdown(); }

bool AudioPlayer::Init(sync::MediaClock* clock, const AudioOptions& opts) {
  clock_ = clock;
  latency_ms_ = opts.latency_ms;
  offset_ms_ = opts.offset_ms;
  {
    std::lock_guard lock(dev_mu_);
    requested_id_ = opts.device_id;
  }
  event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  // Endpoint notifications (default device changed, device plugged/unplugged). Registered on the
  // calling (UI) thread with its own enumerator so the render thread never has to service it.
  notifier_ = std::make_unique<DeviceNotifier>([this](DeviceNotifier::Event ev, const std::string& id) { OnDeviceEvent(ev, id); });
  if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&notify_enumerator_))))
    notify_enumerator_->RegisterEndpointNotificationCallback(notifier_.get());
  pkt_ = av_packet_alloc();
  frame_ = av_frame_alloc();
  running_ = true;
  thread_ = std::thread([this] { RenderLoop(); });
  return true;
}

void AudioPlayer::Shutdown() {
  if (notify_enumerator_ && notifier_) notify_enumerator_->UnregisterEndpointNotificationCallback(notifier_.get());
  notify_enumerator_.Reset();
  if (running_.exchange(false)) {
    if (event_) SetEvent(event_);
    if (thread_.joinable()) thread_.join();
  }
  if (event_) {
    CloseHandle(event_);
    event_ = nullptr;
  }
  std::lock_guard lock(dec_mu_);
  CloseDecoder();
  if (pkt_) av_packet_free(&pkt_);
  if (frame_) av_frame_free(&frame_);
}

AudioStats AudioPlayer::stats() {
  std::lock_guard lock(stats_mu_);
  return stats_;
}

// ---- Decoding (protocol threads) ---------------------------------------------------------------

bool AudioPlayer::OpenDecoder(std::uint8_t ct) {
  CloseDecoder();
  AVCodecID id = AV_CODEC_ID_NONE;
  const std::uint8_t* extra = nullptr;
  int extra_size = 0;
  switch (ct) {
    case 2: id = AV_CODEC_ID_ALAC; extra = kAlacCookie; extra_size = sizeof(kAlacCookie); break;
    case 4: id = AV_CODEC_ID_AAC; extra = kAacLcConfig; extra_size = sizeof(kAacLcConfig); break;
    case 8: id = AV_CODEC_ID_AAC; extra = kAacEldConfig; extra_size = sizeof(kAacEldConfig); break;
    default:
      spdlog::warn("Unsupported audio format ct={} ({})", ct, CodecName(ct));
      return false;
  }
  const AVCodec* codec = avcodec_find_decoder(id);
  if (!codec) {
    spdlog::error("FFmpeg has no decoder for {}", CodecName(ct));
    return false;
  }
  dec_ = avcodec_alloc_context3(codec);
  dec_->sample_rate = kSampleRate;
  av_channel_layout_default(&dec_->ch_layout, kChannels);
  dec_->extradata = static_cast<std::uint8_t*>(av_mallocz(static_cast<size_t>(extra_size) + AV_INPUT_BUFFER_PADDING_SIZE));
  std::memcpy(dec_->extradata, extra, static_cast<size_t>(extra_size));
  dec_->extradata_size = extra_size;
  const int err = avcodec_open2(dec_, codec, nullptr);
  if (err < 0) {
    char buf[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(err, buf, sizeof(buf));
    spdlog::error("Audio decoder open failed ({}): {}", CodecName(ct), buf);
    avcodec_free_context(&dec_);
    return false;
  }
  dec_ct_ = ct;
  spdlog::info("Audio decoder opened: {} 44100 Hz stereo", CodecName(ct));
  std::lock_guard s(stats_mu_);
  stats_.codec_ct = ct;
  return true;
}

void AudioPlayer::CloseDecoder() {
  if (dec_) avcodec_free_context(&dec_);
  if (swr_) swr_free(&swr_);
  dec_ct_ = 0;
}

void AudioPlayer::OnAudioFormat(std::uint8_t ct, std::uint16_t samples_per_frame) {
  spdlog::info("Audio stream: {} ({} samples/frame)", CodecName(ct), samples_per_frame);
  std::lock_guard lock(dec_mu_);
  if (ct != dec_ct_) OpenDecoder(ct);
  ClearQueue();
}

void AudioPlayer::OnAudioPacket(const std::uint8_t* data, std::size_t size, std::int64_t pts_local_ns, std::uint8_t ct) {
  {
    std::lock_guard s(stats_mu_);
    ++stats_.packets;
  }
  std::vector<Chunk> out;
  {
    std::lock_guard lock(dec_mu_);
    if (!dec_ || ct != dec_ct_) {
      if (!OpenDecoder(ct)) return;
    }
    pkt_->data = const_cast<std::uint8_t*>(data);
    pkt_->size = static_cast<int>(size);
    int err = avcodec_send_packet(dec_, pkt_);
    pkt_->data = nullptr;
    pkt_->size = 0;
    if (err < 0) {
      std::lock_guard s(stats_mu_);
      ++stats_.decode_errors;
      return;
    }
    std::int64_t pts = pts_local_ns;
    while (avcodec_receive_frame(dec_, frame_) >= 0) {
      if (!swr_) {
        AVChannelLayout out_layout;
        av_channel_layout_default(&out_layout, kChannels);
        if (swr_alloc_set_opts2(&swr_, &out_layout, AV_SAMPLE_FMT_FLT, kSampleRate, &frame_->ch_layout,
                                static_cast<AVSampleFormat>(frame_->format), frame_->sample_rate, 0, nullptr) < 0 ||
            swr_init(swr_) < 0) {
          spdlog::error("swr_init failed");
          if (swr_) swr_free(&swr_);
          av_frame_unref(frame_);
          return;
        }
      }
      Chunk c;
      c.pts_ns = pts;
      const int max_out = swr_get_out_samples(swr_, frame_->nb_samples);
      c.pcm.resize(static_cast<size_t>(std::max(0, max_out)) * kChannels);
      std::uint8_t* outp = reinterpret_cast<std::uint8_t*>(c.pcm.data());
      const int n = swr_convert(swr_, &outp, max_out, const_cast<const std::uint8_t**>(frame_->extended_data),
                                frame_->nb_samples);
      if (n > 0) {
        c.pcm.resize(static_cast<size_t>(n) * kChannels);
        out.push_back(std::move(c));
      }
      pts += FramesToNs(frame_->nb_samples);
      av_frame_unref(frame_);
    }
  }
  if (out.empty()) return;
  std::lock_guard lock(q_mu_);
  for (auto& c : out) {
    queued_samples_ += c.pcm.size();
    q_.push_back(std::move(c));
  }
  while (queued_samples_ > kMaxQueuedSamples && !q_.empty()) {
    queued_samples_ -= q_.front().pcm.size() - q_.front().pos;
    q_.pop_front();
  }
}

void AudioPlayer::ClearQueue() {
  std::lock_guard lock(q_mu_);
  q_.clear();
  queued_samples_ = 0;
}

void AudioPlayer::OnAudioFlush() { ClearQueue(); }

void AudioPlayer::OnAudioStop() {
  ClearQueue();
  std::lock_guard lock(dec_mu_);
  CloseDecoder();
}

void AudioPlayer::OnAudioVolume(float db) {
  float gain = 0.0f;
  if (db > -30.0f && db <= 0.0f) gain = std::pow(10.0f, db / 20.0f);
  else if (db > 0.0f) gain = 1.0f;
  gain_ = gain;
  spdlog::info("AirPlay volume {:.1f} dB -> gain {:.3f}", db, gain);
}

// ---- Device selection -------------------------------------------------------------------------

void AudioPlayer::SetOutputDevice(const std::string& id) {
  {
    std::lock_guard lock(dev_mu_);
    if (id == requested_id_) return;
    requested_id_ = id;
  }
  spdlog::info("Audio output device requested: {}", id.empty() ? "Windows default" : id);
  reopen_ = true;
  if (event_) SetEvent(event_);
}

void AudioPlayer::SetDeviceListChangedCallback(std::function<void()> cb) {
  std::lock_guard lock(dev_mu_);
  on_list_changed_ = std::move(cb);
}

// System notification thread: only flags and signals (no enumerator calls here).
void AudioPlayer::OnDeviceEvent(DeviceNotifier::Event ev, const std::string& id) {
  std::function<void()> cb;
  {
    std::lock_guard lock(dev_mu_);
    cb = on_list_changed_;
    if (ev == DeviceNotifier::Event::DefaultChanged) {
      if (requested_id_.empty() || active_id_ != requested_id_) reopen_ = true;  // following default
    } else {
      // A device appeared or disappeared: reopen if it is the one in use (it may be gone) or the
      // one the user selected (it may be back).
      if (id == active_id_ || (!requested_id_.empty() && id == requested_id_)) reopen_ = true;
    }
  }
  if (reopen_ && event_) SetEvent(event_);
  if (cb) cb();
}

// ---- WASAPI render thread ---------------------------------------------------------------------

bool AudioPlayer::OpenDevice() {
  CloseDevice();
  HRESULT hr = S_OK;
  if (!enumerator_) {
    hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator_));
    if (FAILED(hr)) return false;
  }
  std::string wanted;
  {
    std::lock_guard lock(dev_mu_);
    wanted = requested_id_;
  }
  ComPtr<IMMDevice> device;
  bool following_default = true;
  if (!wanted.empty()) {
    DWORD state = 0;
    hr = enumerator_->GetDevice(Utf8ToWide(wanted).c_str(), &device);
    if (SUCCEEDED(hr) && SUCCEEDED(device->GetState(&state)) && state == DEVICE_STATE_ACTIVE) {
      following_default = false;
    } else {
      spdlog::warn("Selected audio device is not available; using the Windows default until it returns");
      device.Reset();
    }
  }
  if (!device) {
    hr = enumerator_->GetDefaultAudioEndpoint(eRender, eConsole, &device);
    if (FAILED(hr)) return false;
  }
  hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client_.GetAddressOf()));
  if (FAILED(hr)) return false;

  WAVEFORMATEXTENSIBLE fmt{};
  fmt.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
  fmt.Format.nChannels = kChannels;
  fmt.Format.nSamplesPerSec = kSampleRate;
  fmt.Format.wBitsPerSample = 32;
  fmt.Format.nBlockAlign = kChannels * 4;
  fmt.Format.nAvgBytesPerSec = kSampleRate * fmt.Format.nBlockAlign;
  fmt.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
  fmt.Samples.wValidBitsPerSample = 32;
  fmt.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
  fmt.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;

  const REFERENCE_TIME buffer_hns = 400000;  // 40 ms
  hr = client_->Initialize(AUDCLNT_SHAREMODE_SHARED,
                           AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                               AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                           buffer_hns, 0, &fmt.Format, nullptr);
  if (FAILED(hr)) {
    spdlog::error("IAudioClient::Initialize failed (0x{:08x})", static_cast<unsigned>(hr));
    client_.Reset();
    return false;
  }
  client_->SetEventHandle(event_);
  client_->GetBufferSize(&buffer_frames_);
  REFERENCE_TIME lat = 0;
  client_->GetStreamLatency(&lat);
  stream_latency_ns_ = static_cast<std::int64_t>(lat) * 100;
  hr = client_->GetService(IID_PPV_ARGS(&render_));
  if (FAILED(hr)) {
    client_.Reset();
    return false;
  }
  client_->Start();

  LPWSTR id = nullptr;
  std::string active;
  if (SUCCEEDED(device->GetId(&id))) active = WideToUtf8(id);
  CoTaskMemFree(id);
  const std::string name = DeviceFriendlyName(device.Get());
  {
    std::lock_guard lock(dev_mu_);
    active_id_ = active;
  }
  spdlog::info("WASAPI output open: \"{}\"{} buffer {} frames, stream latency {:.1f} ms", name,
               following_default ? " (Windows default)," : ",", buffer_frames_, stream_latency_ns_ / 1e6);
  std::lock_guard s(stats_mu_);
  stats_.device_open = true;
  stats_.device_name = name;
  stats_.following_default = following_default;
  return true;
}

void AudioPlayer::CloseDevice() {
  if (client_) client_->Stop();
  render_.Reset();
  client_.Reset();
  std::lock_guard s(stats_mu_);
  stats_.device_open = false;
}

void AudioPlayer::RenderLoop() {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  DWORD task_index = 0;
  HANDLE task = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task_index);

  while (running_) {
    // Device switch: only the IAudioClient is replaced. The decoded queue (with its presentation
    // times) stays, so the first write on the new device lands at the right sync position.
    if (reopen_.exchange(false) && client_) {
      const std::int64_t t0 = sync::MediaClock::NowNs();
      CloseDevice();
      const bool ok = OpenDevice();
      const double ms = (sync::MediaClock::NowNs() - t0) / 1e6;
      spdlog::info("Audio device switch {} in {:.1f} ms", ok ? "done" : "failed", ms);
      std::lock_guard s(stats_mu_);
      stats_.last_switch_ms = ms;
    }
    if (!client_) {
      if (!OpenDevice()) {
        WaitForSingleObject(event_, 1000);  // a device change or SetOutputDevice wakes this early
        continue;
      }
    }
    WaitForSingleObject(event_, 100);
    if (!running_) break;
    if (reopen_) continue;

    UINT32 padding = 0;
    HRESULT hr = client_->GetCurrentPadding(&padding);
    if (FAILED(hr)) {
      spdlog::warn("Audio device lost (0x{:08x}); reopening", static_cast<unsigned>(hr));
      CloseDevice();
      continue;
    }
    const UINT32 free_frames = buffer_frames_ - padding;
    if (free_frames == 0) continue;
    BYTE* buf = nullptr;
    hr = render_->GetBuffer(free_frames, &buf);
    if (FAILED(hr)) {
      CloseDevice();
      continue;
    }
    float* out = reinterpret_cast<float*>(buf);
    const float gain = muted_ ? 0.0f : gain_.load();
    const std::int64_t now = sync::MediaClock::NowNs();
    const std::int64_t first_play = now + FramesToNs(padding) + stream_latency_ns_;
    // Configured latency + user offset + whatever extra delay the video pipeline currently needs
    // (shared through the media clock so lip sync holds when video adapts its playout delay).
    const std::int64_t delay_ns = (static_cast<std::int64_t>(latency_ms_.load()) + offset_ms_.load()) * 1'000'000 +
                                  (clock_ ? clock_->av_extra_delay_ns() : 0);

    std::uint64_t played = 0, dropped = 0, silence = 0;
    double sync_err_ms = 0;
    UINT32 written = 0;
    {
      std::lock_guard lock(q_mu_);
      while (written < free_frames) {
        if (q_.empty()) {
          const UINT32 n = free_frames - written;
          std::memset(out + static_cast<size_t>(written) * kChannels, 0, static_cast<size_t>(n) * kChannels * sizeof(float));
          written += n;
          break;
        }
        Chunk& c = q_.front();
        const std::int64_t remaining = static_cast<std::int64_t>((c.pcm.size() - c.pos) / kChannels);
        const std::int64_t sample_time = c.pts_ns + delay_ns + FramesToNs(static_cast<std::int64_t>(c.pos / kChannels));
        const std::int64_t play_time = first_play + FramesToNs(written);
        const std::int64_t err = sample_time - play_time;  // > 0: early, < 0: late
        sync_err_ms = err / 1e6;
        if (err > kSyncToleranceNs) {
          const UINT32 n = static_cast<UINT32>(std::min<std::int64_t>(free_frames - written, std::max<std::int64_t>(1, NsToFrames(err))));
          std::memset(out + static_cast<size_t>(written) * kChannels, 0, static_cast<size_t>(n) * kChannels * sizeof(float));
          written += n;
          silence += n;
          continue;
        }
        if (err < -kSyncToleranceNs) {
          const std::int64_t skip = std::min<std::int64_t>(remaining, std::max<std::int64_t>(1, NsToFrames(-err)));
          c.pos += static_cast<std::size_t>(skip) * kChannels;
          queued_samples_ -= static_cast<std::size_t>(skip) * kChannels;
          dropped += static_cast<std::uint64_t>(skip);
          if (c.pos >= c.pcm.size()) q_.pop_front();
          continue;
        }
        const UINT32 n = static_cast<UINT32>(std::min<std::int64_t>(free_frames - written, remaining));
        const float* src = c.pcm.data() + c.pos;
        float* dst = out + static_cast<size_t>(written) * kChannels;
        for (size_t i = 0; i < static_cast<size_t>(n) * kChannels; ++i) dst[i] = src[i] * gain;
        c.pos += static_cast<size_t>(n) * kChannels;
        queued_samples_ -= static_cast<size_t>(n) * kChannels;
        written += n;
        played += n;
        if (c.pos >= c.pcm.size()) q_.pop_front();
      }
    }
    render_->ReleaseBuffer(free_frames, 0);
    std::lock_guard s(stats_mu_);
    stats_.frames_played += played;
    stats_.frames_dropped_late += dropped;
    stats_.frames_silence_inserted += played ? silence : 0;
    if (played) stats_.last_sync_error_ms = sync_err_ms;
  }
  CloseDevice();
  if (task) AvRevertMmThreadCharacteristics(task);
  enumerator_.Reset();
  CoUninitialize();
}

}  // namespace mar::audio
