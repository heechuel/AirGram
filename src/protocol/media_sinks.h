#pragma once
#include <cstddef>
#include <cstdint>

namespace mar::protocol {

// Receives the decrypted mirroring video stream (H.264 / HEVC Annex-B, SPS/PPS prepended to
// key frames). Called on protocol threads.
class IVideoSink {
 public:
  virtual ~IVideoSink() = default;
  virtual void OnVideoCodec(bool h265) = 0;
  // pts_local_ns: presentation time on the shared media clock. ntp_local_ns: the same timestamp
  // converted by UxPlay's NTP sync (0 when unknown), kept for timing diagnostics.
  virtual void OnVideoFrame(const std::uint8_t* data, std::size_t size, std::int64_t pts_local_ns,
                            std::int64_t ntp_local_ns, bool h265) = 0;
  virtual void OnVideoFlush() = 0;
  virtual void OnVideoStop() = 0;  // stream ended or reset; show idle screen
};

// Receives decrypted compressed audio frames. ct: 1 PCM, 2 ALAC, 4 AAC-LC, 8 AAC-ELD.
class IAudioSink {
 public:
  virtual ~IAudioSink() = default;
  virtual void OnAudioFormat(std::uint8_t ct, std::uint16_t samples_per_frame) = 0;
  virtual void OnAudioPacket(const std::uint8_t* data, std::size_t size, std::int64_t pts_local_ns,
                             std::uint8_t ct) = 0;
  virtual void OnAudioFlush() = 0;
  virtual void OnAudioVolume(float airplay_db) = 0;  // -30..0, -144 = mute
  virtual void OnAudioStop() = 0;
};

}  // namespace mar::protocol
