#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

#include "common/config.h"
#include "protocol/media_sinks.h"
#include "sync/media_clock.h"

struct raop_s;
struct dnssd_s;

namespace mar::protocol {

// Owns the UxPlay protocol stack (RTSP/HTTP control server on TCP, pairing, FairPlay handshake
// module used unmodified, mirroring and audio RTP, NTP timing) and forwards media to the sinks.
//
// The control server listens on two sockets, IPv4 and IPv6 (V6ONLY, link-local zone ids kept),
// so senders that connect over fe80:: addresses are accepted.
class AirPlayServer {
 public:
  struct Callbacks {
    std::function<void()> on_connection_reset;  // called on a protocol thread
    std::function<void(const std::string& who)> on_client;
  };

  AirPlayServer() = default;
  ~AirPlayServer();
  AirPlayServer(const AirPlayServer&) = delete;
  AirPlayServer& operator=(const AirPlayServer&) = delete;

  // Starts the server. On success cfg.pk and cfg.features are updated with the values the
  // discovery module must advertise, and port() returns the bound TCP port.
  bool Start(Config& cfg, IVideoSink* video, IAudioSink* audio, sync::MediaClock* clock,
             Callbacks cbs);
  void Stop();
  bool running() const { return raop_ != nullptr; }
  std::uint16_t port() const { return port_; }

  // Internal: used by the C callbacks.
  IVideoSink* video() const { return video_; }
  IAudioSink* audio() const { return audio_; }
  sync::MediaClock* clock() const { return clock_; }
  const Callbacks& callbacks() const { return cbs_; }
  std::atomic<int> open_connections{0};

  // Refuse senders other than the one currently connected (any thread).
  void SetBlockNewConnections(bool block) { block_new_ = block; }
  bool block_new_connections() const { return block_new_.load(); }
  // Internal (C callbacks): admission decision and bookkeeping of the connected sender.
  // `remote_ip` is the address of the very connection that sent the SETUP (patched UxPlay
  // callback, docs/security-hardening-design.md 3), never another connection's.
  bool AdmitClient(const std::string& device_id, const std::string& model, const std::string& remote_ip);
  void ForgetClient();
  int log_level() const { return log_level_.load(); }

  // Address of the admitted sender's SETUP connection ("" when none): IPv4, fe80::...%zone or full
  // IPv6. Used as the touch-control target.
  std::string client_ip() const;
  // Numeric address text as UxPlay writes it (digits, hex, '.', ':', '%'; at most 64 characters).
  static bool IsAddressText(const std::string& ip);
  // Model string the admitted sender sent (e.g. "MacBookPro18,3", "iPhone14,2"; "" when none).
  std::string client_model() const;
  // Mac / iMac models (MVP 5: only a Mac is expected to follow a portrait display size).
  static bool IsMacModel(const std::string& model);

 private:
  raop_s* raop_ = nullptr;
  dnssd_s* dnssd_ = nullptr;
  std::uint16_t port_ = 0;
  IVideoSink* video_ = nullptr;
  IAudioSink* audio_ = nullptr;
  sync::MediaClock* clock_ = nullptr;
  Callbacks cbs_;
  std::atomic<bool> block_new_{false};
  mutable std::mutex client_mu_;
  std::string active_client_id_;

  std::string client_ip_;
  std::string client_model_;
  std::atomic<int> log_level_{6};  // LOGGER_INFO
};

}  // namespace mar::protocol
