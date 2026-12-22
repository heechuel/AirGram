#pragma once
#include <windows.h>
#include <d3d11_4.h>
#include <dxgi1_5.h>
#include <wrl/client.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "protocol/media_sinks.h"
#include "sync/media_clock.h"
#include "video/overlay_hook.h"

struct AVBufferRef;
struct AVCodecContext;
struct AVFrame;
struct AVPacket;
struct SwsContext;

namespace mar::video {

struct VideoOptions {
  bool hw_decode = true;
  bool vsync = true;
  bool video_sync = true;  // false: present every frame on decode (newest wins), Present(0)
  int late_drop_ms = 50;
  int latency_ms = 100;
};

struct VideoStats {
  std::uint64_t received = 0;
  std::uint64_t decoded = 0;
  std::uint64_t presented = 0;
  std::uint64_t dropped_late = 0;
  std::uint64_t decode_errors = 0;
  std::uint64_t forced_presents = 0;  // late frames shown anyway (only/newest frame, or 100 ms gap)
  double video_adj_ms = 0;            // adaptive per-stream playout offset of the video timeline
  int width = 0;
  int height = 0;
  bool h265 = false;
  bool hw_active = false;
  bool vp_path = false;  // D3D11 Video Processor (zero-copy) vs shader path
  bool streaming = false;
  bool picture = false;  // a decoded frame is on screen (false: idle background / idle screen)
  int rotation = 0;      // clockwise rotation of the picture on screen (0/90/180/270), MVP 5
  bool vp_rotation = false;  // the Video Processor rotates by itself (else VP + shader rotation)
};

// Mirroring video pipeline:
//   Annex-B packets -> decode thread (FFmpeg, D3D11VA or software)
//   -> render thread (waits for pts + latency + adaptive video offset; drops late frames only
//      while a newer frame is queued and the screen was updated within the last 100 ms)
//   -> D3D11 Video Processor blit straight from the decoder texture (zero-copy),
//      or NV12 upload + pixel shader when the Video Processor is unavailable or frames are in
//      system memory (software decode / transfer fallback).
class VideoRenderer final : public protocol::IVideoSink {
 public:
  VideoRenderer();
  ~VideoRenderer() override;

  bool Init(HWND hwnd, const VideoOptions& opts, sync::MediaClock* clock);
  void Shutdown();

  void NotifyResize();                 // call from the window thread on WM_SIZE
  void RequestHwDecode(bool enable);   // applied at the next key frame
  bool hw_decode_requested() const { return want_hw_.load(); }
  // Runtime changes from the settings panel (any thread).
  void SetVsync(bool on) { vsync_ = on; }
  void SetLateDropMs(int ms) { late_drop_ms_ = ms; }
  void SetLatencyMs(int ms) { latency_ms_ = ms; }
  // Receiver-side rotation (MVP 5): degrees clockwise (0/90/180/270), and whether to add a quarter
  // turn when the picture and the window differ in orientation. The picture is re-presented at once.
  void SetRotation(int degrees, bool rotate_to_fill);
  // Overlay drawn over the video (set before Init, or never). RequestOverlayRedraw asks the
  // render thread to re-present the current picture with the overlay (any thread).
  void SetOverlay(IOverlayRenderer* overlay) { overlay_ = overlay; }
  void RequestOverlayRedraw();
  VideoStats stats();

  // IVideoSink
  void OnVideoCodec(bool h265) override;
  void OnVideoFrame(const std::uint8_t* data, std::size_t size, std::int64_t pts_local_ns,
                    std::int64_t ntp_local_ns, bool h265) override;
  void OnVideoFlush() override;
  void OnVideoStop() override;

 private:
  struct Packet {
    std::vector<std::uint8_t> data;
    std::int64_t pts_ns = 0;
    bool h265 = false;
    bool keyframe = false;
  };
  struct Decoded {
    AVFrame* frame = nullptr;  // owned
    std::int64_t pts_ns = 0;
    std::int64_t ready_ns = 0;  // local time the decoded frame became available
  };

  bool CreateDevice();
  bool CreateSwapChain();
  bool CreateShaderPath();
  void CreateHwDeviceContext();

  void DecodeLoop();
  bool OpenDecoder(bool h265, bool hw);
  void CloseDecoder();
  void DecodePacket(Packet& pkt);

  void RenderLoop();
  void HandleResize();
  bool PresentFrame(AVFrame* frame, bool count_stats);
  void KeepAsLastFrame(AVFrame* frame);  // takes ownership
  void ReleaseLastFrame();
  void ResetVideoTiming();
  void UpdateVideoOffset();
  void PublishAvDelay();
  void MaybeLogTiming(std::int64_t now);
  int EffectiveRotation(int frame_w, int frame_h) const;
  bool RenderWithVideoProcessor(AVFrame* frame, const RECT& dst, int rotation);
  bool RenderWithShader(AVFrame* frame, const RECT& dst, int rotation);
  // Draws srv into dst on the back buffer with the given rotation (ps = NV12 or RGB shader).
  void DrawQuad(ID3D11PixelShader* ps, ID3D11ShaderResourceView* const* srvs, UINT count, UINT slot, const RECT& dst,
                int rotation);
  void ClearAndPresentIdle();
  void RenderOverlay(bool idle);
  void RedrawStill();
  void Present();
  RECT LetterboxRect(int src_w, int src_h) const;
  void ClearDecodedQueue();
  void LockContext();
  void UnlockContext();

  HWND hwnd_ = nullptr;
  VideoOptions opts_;
  std::atomic<bool> vsync_{true};
  std::atomic<int> late_drop_ms_{50};
  std::atomic<int> latency_ms_{100};
  IOverlayRenderer* overlay_ = nullptr;
  std::atomic<bool> overlay_redraw_{false};
  bool overlay_was_visible_ = false;
  bool overlay_idle_drawn_ = false;        // render thread: the last overlay frame drew the idle screen
  std::int64_t last_any_present_ns_ = 0;  // render thread: last Present of any kind
  sync::MediaClock* clock_ = nullptr;

  Microsoft::WRL::ComPtr<ID3D11Device> device_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
  Microsoft::WRL::ComPtr<ID3D11VideoDevice> video_device_;
  Microsoft::WRL::ComPtr<ID3D11VideoContext> video_context_;
  Microsoft::WRL::ComPtr<IDXGISwapChain1> swap_chain_;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv_;
  Microsoft::WRL::ComPtr<ID3D11VideoProcessorOutputView> vp_output_view_;
  Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> vp_enum_;
  Microsoft::WRL::ComPtr<ID3D11VideoProcessor> vp_;
  std::map<std::pair<ID3D11Texture2D*, int>, Microsoft::WRL::ComPtr<ID3D11VideoProcessorInputView>> vp_inputs_;
  int vp_in_w_ = 0, vp_in_h_ = 0, vp_out_w_ = 0, vp_out_h_ = 0;
  bool vp_broken_ = false;
  // Rotation (MVP 5). vp_can_rotate_: D3D11_VIDEO_PROCESSOR_FEATURE_CAPS_ROTATION of vp_enum_.
  // Without it the VP converts into rot_tex_ (BGRA, frame size, GPU only) and DrawQuad rotates.
  std::atomic<int> rotation_{0};
  std::atomic<bool> rotate_fill_{false};
  bool vp_can_rotate_ = false;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> rot_tex_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> rot_srv_;
  Microsoft::WRL::ComPtr<ID3D11VideoProcessorOutputView> rot_view_;
  int rot_w_ = 0, rot_h_ = 0;
  int last_rotation_logged_ = -1;
  bool tearing_supported_ = false;
  int back_w_ = 0, back_h_ = 0;

  // Render-thread state: last presented frame (re-presented immediately after a resize, so the
  // window never waits for the sender's next frame) and the adaptive video timing.
  AVFrame* last_frame_ = nullptr;
  std::int64_t video_adj_ns_ = 0;       // added to every frame's target (video-only, never the shared clock)
  std::int64_t published_av_delay_ns_ = 0;
  std::int64_t last_present_ns_ = 0;
  std::int64_t next_timing_log_ns_ = 0;
  // out_mu_-protected, written by the decode thread: availability lag (ready - (pts + latency)) of
  // the frames decoded in the last 2 s. The video offset follows the minimum of this window, so it
  // rises when the network/decoder is slow and falls back as soon as frames arrive faster again.
  std::deque<std::pair<std::int64_t, std::int64_t>> lag_window_;  // (ready_ns, lag_ns)

  // stats_mu_-protected timing diagnostics, reset every 10 s by MaybeLogTiming.
  struct TimingWindow {
    std::uint64_t packets = 0;
    std::uint64_t bytes = 0;                                         // payload received
    std::int64_t arrival_min = 0, arrival_max = 0, arrival_sum = 0;  // arrival - pts (shared clock)
    std::uint64_t ntp_count = 0;
    std::int64_t ntp_min = 0, ntp_max = 0, ntp_sum = 0;              // arrival - UxPlay NTP local time
    std::int64_t max_packet_gap = 0;                                 // longest pause between packets
    std::int64_t cb_max = 0;                                         // longest OnVideoFrame call
    std::uint64_t cb_over_2ms = 0;
    std::uint64_t frames = 0;
    std::int64_t queue_wait_max = 0;                                 // present - ready
  } tw_;
  std::int64_t last_packet_ns_ = 0;
  std::int64_t next_backlog_warn_ns_ = 0;  // rate limit of the "stream backlog" warning

  // Shader path resources.
  Microsoft::WRL::ComPtr<ID3D11VertexShader> vs_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_rgb_;  // samples an RGB texture (rot_tex_)
  Microsoft::WRL::ComPtr<ID3D11Buffer> cb_rot_;       // vertex shader constant: rotation
  int cb_rot_value_ = -1;
  Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> tex_y_, tex_uv_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv_y_, srv_uv_;
  int tex_w_ = 0, tex_h_ = 0;
  AVFrame* sw_frame_ = nullptr;   // hw -> system memory transfer target
  AVFrame* nv12_frame_ = nullptr; // conversion target (NV12)
  SwsContext* sws_ = nullptr;
  bool shader_ready_ = false;

  // FFmpeg.
  AVBufferRef* hw_device_ = nullptr;
  AVCodecContext* dec_ = nullptr;
  AVPacket* pkt_ = nullptr;
  bool dec_h265_ = false;
  bool dec_hw_ = false;
  std::atomic<bool> want_hw_{true};
  std::atomic<bool> reopen_requested_{false};

  // Threads and queues.
  std::atomic<bool> running_{false};
  std::thread decode_thread_;
  std::thread render_thread_;
  std::mutex in_mu_;
  std::condition_variable in_cv_;
  std::deque<Packet> in_q_;
  std::mutex out_mu_;
  std::condition_variable out_cv_;
  std::deque<Decoded> out_q_;
  std::atomic<bool> resize_pending_{true};
  std::atomic<bool> idle_pending_{true};
  std::atomic<bool> flush_pending_{false};
  int consecutive_late_ = 0;
  std::atomic<bool> need_keyframe_{true};
  int consecutive_decode_errors_ = 0;

  std::mutex stats_mu_;
  VideoStats stats_;
};

}  // namespace mar::video
