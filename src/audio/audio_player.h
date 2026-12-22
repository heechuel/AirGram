#pragma once
#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

#include <memory>
#include <string>

#include "audio/audio_devices.h"
#include "protocol/media_sinks.h"
#include "sync/media_clock.h"

struct AVCodecContext;
struct AVFrame;
struct AVPacket;
struct SwrContext;

namespace mar::audio {

struct AudioOptions {
  int latency_ms = 100;  // shared playout latency (same value as video)
  int offset_ms = 0;     // user offset, + = later
  std::string device_id; // output endpoint (UTF-8 IMMDevice id), empty = Windows default
};

struct AudioStats {
  std::uint64_t packets = 0;
  std::uint64_t decode_errors = 0;
  std::uint64_t frames_played = 0;
  std::uint64_t frames_dropped_late = 0;
  std::uint64_t frames_silence_inserted = 0;
  int codec_ct = 0;
  bool device_open = false;
  std::string device_name;      // friendly name of the endpoint in use
  bool following_default = true; // no specific device selected (or it is absent)
  double last_switch_ms = 0;     // how long the last device (re)open took
  double last_sync_error_ms = 0;
};

// Audio pipeline:
//   compressed frame (ALAC / AAC-LC / AAC-ELD) -> FFmpeg decode -> float stereo 44.1 kHz
//   -> queue with local presentation time -> WASAPI shared-mode render thread (default device)
// Each write computes when the next sample will actually be heard (padding + stream latency) and
// compares it with the sample's presentation time on the shared media clock: early -> silence,
// late -> skip, so audio stays locked to the same timeline as video.
class AudioPlayer final : public protocol::IAudioSink {
 public:
  AudioPlayer();
  ~AudioPlayer() override;

  bool Init(sync::MediaClock* clock, const AudioOptions& opts);
  void Shutdown();
  void SetMuted(bool muted) { muted_ = muted; }
  // Runtime changes from the settings panel (any thread).
  void SetLatencyMs(int ms) { latency_ms_ = ms; }
  void SetOffsetMs(int ms) { offset_ms_ = ms; }
  // Selects the output endpoint (UTF-8 IMMDevice id, empty = Windows default). The render thread
  // closes the current IAudioClient and opens the new one; queued audio and the protocol
  // session are kept, so playback continues on the new device at the right position.
  void SetOutputDevice(const std::string& id);
  // Called (on a system thread) when the endpoint list or the default device changes.
  void SetDeviceListChangedCallback(std::function<void()> cb);
  bool muted() const { return muted_.load(); }
  AudioStats stats();

  // IAudioSink
  void OnAudioFormat(std::uint8_t ct, std::uint16_t samples_per_frame) override;
  void OnAudioPacket(const std::uint8_t* data, std::size_t size, std::int64_t pts_local_ns,
                     std::uint8_t ct) override;
  void OnAudioFlush() override;
  void OnAudioVolume(float airplay_db) override;
  void OnAudioStop() override;

  static constexpr int kSampleRate = 44100;
  static constexpr int kChannels = 2;

 private:
  struct Chunk {
    std::int64_t pts_ns = 0;
    std::vector<float> pcm;  // interleaved stereo
    std::size_t pos = 0;     // in samples (not frames)
  };

  bool OpenDecoder(std::uint8_t ct);
  void CloseDecoder();
  void RenderLoop();
  bool OpenDevice();
  void OnDeviceEvent(DeviceNotifier::Event ev, const std::string& id);
  void CloseDevice();
  void ClearQueue();

  sync::MediaClock* clock_ = nullptr;
  std::atomic<int> latency_ms_{100};
  std::atomic<int> offset_ms_{0};

  // Device selection. requested_id_ is written by SetOutputDevice; active_id_ (render thread)
  // is the endpoint currently open. reopen_ asks the render thread to reopen.
  std::mutex dev_mu_;
  std::string requested_id_;
  std::string active_id_;
  std::atomic<bool> reopen_{false};
  std::unique_ptr<DeviceNotifier> notifier_;
  Microsoft::WRL::ComPtr<IMMDeviceEnumerator> notify_enumerator_;
  std::function<void()> on_list_changed_;

  std::mutex dec_mu_;
  AVCodecContext* dec_ = nullptr;
  AVPacket* pkt_ = nullptr;
  AVFrame* frame_ = nullptr;
  SwrContext* swr_ = nullptr;
  std::uint8_t dec_ct_ = 0;

  std::mutex q_mu_;
  std::deque<Chunk> q_;
  std::size_t queued_samples_ = 0;

  Microsoft::WRL::ComPtr<IMMDeviceEnumerator> enumerator_;
  Microsoft::WRL::ComPtr<IAudioClient> client_;
  Microsoft::WRL::ComPtr<IAudioRenderClient> render_;
  HANDLE event_ = nullptr;
  UINT32 buffer_frames_ = 0;
  std::int64_t stream_latency_ns_ = 0;

  std::atomic<bool> running_{false};
  std::atomic<bool> muted_{false};
  std::atomic<float> gain_{1.0f};
  std::thread thread_;

  std::mutex stats_mu_;
  AudioStats stats_;
};

}  // namespace mar::audio
