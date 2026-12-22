#pragma once
#include <winsock2.h>
#include <ws2tcpip.h>

#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "input/gesture_engine.h"
#include "input/keyboard_map.h"
#include "input/touch_protocol.h"

namespace mar::input {

// Sends gesture states to mac-touch-agent over UDP (docs/mvp4-touch-design.md 2.4 / 3).
// One dual-stack IPv6 socket serves IPv4 (as ::ffff:a.b.c.d) and IPv6 targets, including
// link-local fe80::...%zone addresses. A worker thread pings the agent once per second and
// receives its signed Pong (agent nonce, display size, round-trip time); states are only sent once
// a Pong was verified, so nothing leaves the PC for an unpaired or absent agent.
class TouchSender {
 public:
  enum class State { Off, NoSession, NoCode, Waiting, Connected };
  struct Status {
    State state = State::Off;
    double rtt_ms = 0;
    int display_w = 0, display_h = 0;
    std::string target;  // address being used
    std::vector<MacDisplay> displays;  // the Mac's display list (empty until received)
    std::uint32_t list_version = 0;
    std::uint32_t effective_display = 0;  // CGDirectDisplayID sent in State / Ping, 0 = agent decides
    std::uint32_t chosen_display = 0;     // display the agent reported using
    bool selection_missing = false;       // the selected display is not connected: automatic instead
    bool target_supported = true;  // false: the agent predates target selection (always its own display)
    bool agent_paused = false;     // Connected, but paused in the Mac menu bar app (Pong kAgentPaused)
    bool keyboard_supported = false;  // Connected and the agent injects Key packets (Pong kKeyboardCapable, 1.4)
  };

  // Source of session ids (part of the GCM nonce): nullopt when no random value could be drawn.
  // Then nothing is sent; a constant fallback would repeat nonces under the same key.
  using RandomSource = std::optional<std::uint64_t> (*)();
  static std::optional<std::uint64_t> SystemRandom();  // BCryptGenRandom

  // `random` and `first_seq` are for tests (a failing generator, a counter about to wrap).
  explicit TouchSender(RandomSource random = SystemRandom, std::uint32_t first_seq = 0);
  ~TouchSender();
  TouchSender(const TouchSender&) = delete;
  TouchSender& operator=(const TouchSender&) = delete;

  bool Start();  // creates the socket and the worker thread (needs WSAStartup)
  void Stop();

  // F1 > 터치 / 펜 > 터치 대상. display_id 0 = "자동 (AirPlay 화면 우선)": the display named like
  // receiver_name (AutoDisplay), else the agent's own choice. A selected display that is not
  // connected falls back to automatic (found again by name if its ID changed).
  struct TargetChoice {
    std::uint32_t display_id = 0;
    std::string display_name;
    std::string receiver_name;
  };

  // Any thread.
  void Configure(bool enabled, std::uint16_t port, const std::string& pairing_code, const TargetChoice& target = {});
  void SetTarget(const std::string& ip);  // the AirPlay sender's address, "" = no session
  void PingNow() { ping_now_ = true; }    // next Ping right away (F1 "페어링"), not on the 1 s tick
  Status status() const;

  // Window thread: one packet per gesture state. Dropped unless Connected.
  void SendState(const PointerState& s);
  // Window thread: one Key packet (docs/mvp6-keyboard-design.md 3). Dropped (false) unless Connected
  // to an agent that supports keys. While the bitmap holds keys the worker repeats it every 100 ms
  // so the agent's 500 ms release timeout only fires when the receiver really went silent.
  bool SendKey(const KeyMessage& m);

  // "192.168.0.2", "fe80::1:2:3:4%15", "2001:db8::1" -> IPv6 socket address (IPv4 mapped).
  static bool ResolveTarget(const std::string& ip, std::uint16_t port, sockaddr_in6& out);

 private:
  void Worker();
  // Returns the seq used, 0 if sendto failed.
  std::uint32_t SendPacket(Packet p, const sockaddr_in6& to, const Key& key);
  std::uint64_t CurrentSession() const;
  void ResetDiagnosticsLocked();
  void RecomputeTargetLocked();  // effective_ from choice_ and displays_
  void HandleDisplayList(const std::uint8_t* data, std::size_t size);  // mu_ held

  SOCKET sock_ = INVALID_SOCKET;
  std::thread worker_;
  std::atomic<bool> running_{false};
  // The session and its packet counter form the GCM nonce of every packet sent (MTA2).
  RandomSource random_;
  mutable std::mutex seq_mu_;
  std::uint64_t session_ = 0;
  bool have_session_ = false;  // false: no random session yet, nothing may be sent
  std::uint32_t seq_ = 0;
  bool warned_random_ = false;
  std::atomic<bool> ping_now_{false};      // target display changed: ask for its size at once
  std::atomic<bool> list_request_{false};  // the agent's display list changed: ask for it

  mutable std::mutex mu_;
  bool enabled_ = false;
  std::uint16_t port_ = kDefaultTouchPort;
  std::string code_;
  TargetChoice choice_;
  std::uint32_t effective_ = 0;
  bool selection_missing_ = false;
  std::vector<MacDisplay> displays_;
  std::uint32_t list_version_ = 0;        // version of displays_
  std::int64_t last_list_request_ms_ = 0;
  std::uint32_t chosen_display_ = 0;
  Key key_{};
  std::string target_ip_;
  sockaddr_in6 target_{};
  bool target_ok_ = false;
  std::uint64_t agent_nonce_ = 0;
  std::int64_t last_pong_ms_ = 0;
  double rtt_ms_ = 0;
  int display_w_ = 0, display_h_ = 0;
  bool target_supported_ = true;
  bool agent_paused_ = false;
  bool keyboard_supported_ = false;
  KeyBitmap key_held_{};          // last bitmap sent; repeated while not empty
  std::int64_t last_key_ms_ = 0;  // when a Key packet was last sent
  struct PingInfo {
    std::int64_t sent_ms = 0;
    std::uint32_t target = 0;  // display asked for; the Pong's size counts only if still current
  };
  std::map<std::uint32_t, PingInfo> pings_;  // seq -> ping, last few only

  // Diagnostics (logged once per target / setting change so a silent agent can be told apart
  // from a wrong pairing code or a blocked port).
  int unanswered_ = 0;
  std::int64_t next_warn_ms_ = 0;
  int last_send_error_ = 0;
  bool logged_first_ping_ = false, warned_unreachable_ = false, warned_bad_packet_ = false;
  bool warned_other_source_ = false, logged_lost_ = false;
};

}  // namespace mar::input
