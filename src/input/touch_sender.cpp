#include "input/touch_sender.h"

#include <bcrypt.h>

#include <algorithm>
#include <chrono>
#include <cstring>

#include <spdlog/spdlog.h>

namespace mar::input {
namespace {

constexpr std::int64_t kPingIntervalMs = 1000;
constexpr std::int64_t kAliveMs = 3000;
constexpr std::int64_t kKeyKeepaliveMs = 100;  // Key bitmap repeated while keys are held (agent releases after 500)

std::int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

}  // namespace

std::optional<std::uint64_t> TouchSender::SystemRandom() {
  std::uint64_t v = 0;
  if (!BCRYPT_SUCCESS(
          BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&v), sizeof(v), BCRYPT_USE_SYSTEM_PREFERRED_RNG)))
    return std::nullopt;
  return v;
}

TouchSender::TouchSender(RandomSource random, std::uint32_t first_seq) : random_(random), seq_(first_seq) {
  // A failure here is retried on every send (SendPacket); until then nothing leaves the PC.
  if (const auto s = random_ ? random_() : std::nullopt) {
    session_ = *s;
    have_session_ = true;
  }
}

std::uint64_t TouchSender::CurrentSession() const {
  std::lock_guard lock(seq_mu_);
  return session_;
}
TouchSender::~TouchSender() { Stop(); }

bool TouchSender::ResolveTarget(const std::string& ip, std::uint16_t port, sockaddr_in6& out) {
  if (ip.empty()) return false;
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_DGRAM;
  hints.ai_flags = AI_NUMERICHOST | AI_NUMERICSERV;
  addrinfo* res = nullptr;
  if (getaddrinfo(ip.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res) return false;
  bool ok = false;
  out = sockaddr_in6{};
  out.sin6_family = AF_INET6;
  out.sin6_port = htons(port);
  if (res->ai_family == AF_INET6) {
    std::memcpy(&out, res->ai_addr, sizeof(sockaddr_in6));  // keeps the scope id of fe80::...%zone
    ok = true;
  } else if (res->ai_family == AF_INET) {
    const auto* v4 = reinterpret_cast<const sockaddr_in*>(res->ai_addr);
    out.sin6_addr.u.Byte[10] = 0xff;
    out.sin6_addr.u.Byte[11] = 0xff;
    std::memcpy(&out.sin6_addr.u.Byte[12], &v4->sin_addr, 4);
    ok = true;
  }
  freeaddrinfo(res);
  return ok;
}

bool TouchSender::Start() {
  if (running_) return true;
  sock_ = socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
  if (sock_ == INVALID_SOCKET) {
    spdlog::error("Touch: UDP socket failed ({})", WSAGetLastError());
    return false;
  }
  DWORD v6only = 0;  // dual stack: IPv4 targets as ::ffff:a.b.c.d
  setsockopt(sock_, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&v6only), sizeof(v6only));
  sockaddr_in6 any{};
  any.sin6_family = AF_INET6;
  any.sin6_addr = in6addr_any;
  if (bind(sock_, reinterpret_cast<sockaddr*>(&any), sizeof(any)) != 0) {
    spdlog::error("Touch: bind failed ({})", WSAGetLastError());
    closesocket(sock_);
    sock_ = INVALID_SOCKET;
    return false;
  }
  running_ = true;
  worker_ = std::thread([this] { Worker(); });
  return true;
}

void TouchSender::Stop() {
  if (!running_.exchange(false)) return;
  closesocket(sock_);  // unblocks select/recvfrom
  if (worker_.joinable()) worker_.join();
  sock_ = INVALID_SOCKET;
}

void TouchSender::Configure(bool enabled, std::uint16_t port, const std::string& pairing_code,
                            const TargetChoice& target) {
  // PBKDF2 takes a few hundred ms: derive outside the lock (cached when the code is unchanged).
  const Key key = DeriveKey(pairing_code);
  std::lock_guard lock(mu_);
  if (target.display_id != choice_.display_id || target.display_name != choice_.display_name ||
      target.receiver_name != choice_.receiver_name) {
    const bool user_change = target.display_id != choice_.display_id;
    choice_ = target;
    if (user_change) {
      if (target.display_id == 0) spdlog::info("Touch: target display is automatic (AirPlay display first)");
      else spdlog::info("Touch: target display is {} \"{}\"", target.display_id, target.display_name);
    }
    RecomputeTargetLocked();
  }
  const bool changed = enabled != enabled_ || port != port_ || pairing_code != code_;
  const bool settings_changed = enabled != enabled_ || port != port_;
  enabled_ = enabled;
  port_ = port;
  code_ = pairing_code;
  key_ = key;
  target_ok_ = ResolveTarget(target_ip_, port_, target_);
  if (changed) {
    agent_nonce_ = 0;  // re-handshake with the new settings
    last_pong_ms_ = 0;
    ResetDiagnosticsLocked();
    const std::size_t n = NormalizePairingCode(pairing_code).size();
    if (settings_changed || n == 0 || n == 12)  // not on every keystroke while the code is typed
      spdlog::info("Touch: {} on UDP {}, pairing code {}", enabled ? "enabled" : "disabled", port,
                   n == 0 ? std::string("missing") : n == 12 ? std::string("entered (12 symbols)")
                                                             : "incomplete (" + std::to_string(n) + "/12 symbols)");
  }
}

void TouchSender::RecomputeTargetLocked() {
  std::uint32_t id = 0;
  bool missing = false;
  if (choice_.display_id != 0) {
    const auto by_id = std::find_if(displays_.begin(), displays_.end(),
                                    [&](const MacDisplay& d) { return d.id == choice_.display_id; });
    const auto by_name = std::find_if(displays_.begin(), displays_.end(), [&](const MacDisplay& d) {
      return !choice_.display_name.empty() && d.name == choice_.display_name;
    });
    if (displays_.empty() || by_id != displays_.end()) id = choice_.display_id;  // list unknown yet: try the ID
    else if (by_name != displays_.end()) id = by_name->id;                      // same screen, new ID
    else missing = true;
  }
  if (id == 0) id = AutoDisplay(displays_, choice_.receiver_name);
  if (missing && !selection_missing_)
    spdlog::warn("Touch: selected Mac display {} \"{}\" is not connected; using automatic (AirPlay display first)",
                 choice_.display_id, choice_.display_name);
  selection_missing_ = missing;
  if (id != effective_) {
    effective_ = id;
    display_w_ = display_h_ = 0;  // until the Pong for the new target arrives
    ping_now_ = true;
    if (!displays_.empty()) {
      const auto it = std::find_if(displays_.begin(), displays_.end(), [&](const MacDisplay& d) { return d.id == id; });
      if (it != displays_.end())
        spdlog::info("Touch: touches go to Mac display {} \"{}\" ({}x{} pt)", id, it->name, it->w, it->h);
      else
        spdlog::info("Touch: touches go to the display mac-touch-agent picks (extended display, else built-in)");
    }
  }
}

void TouchSender::SetTarget(const std::string& ip) {
  std::lock_guard lock(mu_);
  if (ip == target_ip_) return;
  target_ip_ = ip;
  target_ok_ = ResolveTarget(ip, port_, target_);
  agent_nonce_ = 0;
  last_pong_ms_ = 0;
  ResetDiagnosticsLocked();
  if (ip.empty()) spdlog::info("Touch: no AirPlay sender address (session ended)");
  else if (target_ok_) spdlog::info("Touch: target is the AirPlay sender {} (UDP {})", ip, port_);
  else spdlog::warn("Touch: cannot use sender address '{}'", ip);
}

void TouchSender::ResetDiagnosticsLocked() {
  unanswered_ = 0;
  next_warn_ms_ = 0;
  last_send_error_ = 0;
  logged_first_ping_ = warned_unreachable_ = warned_bad_packet_ = warned_other_source_ = logged_lost_ = false;
}

TouchSender::Status TouchSender::status() const {
  std::lock_guard lock(mu_);
  Status s;
  s.target = target_ip_;
  s.target_supported = target_supported_;
  s.displays = displays_;
  s.list_version = list_version_;
  s.effective_display = effective_;
  s.chosen_display = chosen_display_;
  s.selection_missing = selection_missing_;
  if (!enabled_) s.state = State::Off;
  else if (!target_ok_) s.state = State::NoSession;
  else if (NormalizePairingCode(code_).empty()) s.state = State::NoCode;
  else if (agent_nonce_ == 0 || NowMs() - last_pong_ms_ > kAliveMs) s.state = State::Waiting;
  else {
    s.state = State::Connected;
    s.rtt_ms = rtt_ms_;
    s.display_w = display_w_;
    s.display_h = display_h_;
    s.agent_paused = agent_paused_;
    s.keyboard_supported = keyboard_supported_;
  }
  return s;
}

std::uint32_t TouchSender::SendPacket(Packet p, const sockaddr_in6& to, const Key& key) {
  {
    // (session, seq) is the GCM nonce: never reuse one. Before the counter wraps, start a new session.
    // No random value (or the same one again, a stuck generator): send nothing rather than repeat a
    // nonce, and try again with the next packet.
    // The lock also covers Encode and sendto: packets leave in seq order even when the keep-alive
    // thread and the UI thread send at once (the Mac drops a lower seq as a replay, which could lose
    // a key event).
    std::unique_lock lock(seq_mu_);
    if (!have_session_ || seq_ == 0xFFFFFFFFu) {
      const auto s = random_ ? random_() : std::nullopt;
      if (!s || (have_session_ && *s == session_)) {
        if (!warned_random_) {
          warned_random_ = true;
          spdlog::error("Touch: no random session id (BCryptGenRandom failed): nothing is sent to the Mac");
        }
        return 0;
      }
      session_ = *s;
      seq_ = 0;
      have_session_ = true;
      warned_random_ = false;
    }
    p.session = session_;
    p.seq = ++seq_;
    const std::optional<Wire> w = Encode(p, key);
    if (!w) return 0;  // no valid key, or BCrypt failed: send nothing
    const int r = sendto(sock_, reinterpret_cast<const char*>(w->data()), static_cast<int>(w->size()), 0,
                         reinterpret_cast<const sockaddr*>(&to), sizeof(to));
    if (r != SOCKET_ERROR) return p.seq;
  }
  {
    const int err = WSAGetLastError();
    std::lock_guard lock(mu_);
    if (err != last_send_error_) spdlog::warn("Touch: sendto {} failed (WSA error {})", target_ip_, err);
    last_send_error_ = err;
    return 0;
  }
}

void TouchSender::SendState(const PointerState& s) {
  if (!running_) return;
  sockaddr_in6 to;
  Key key;
  Packet p;
  {
    std::lock_guard lock(mu_);
    if (!enabled_ || !target_ok_ || agent_nonce_ == 0 || NowMs() - last_pong_ms_ > kAliveMs) return;
    to = target_;
    key = key_;
    p.agent_nonce = agent_nonce_;
    p.set_target_display(effective_);
  }
  p.type = PacketType::State;
  p.buttons = s.buttons;
  p.click_count = s.click_count;
  if (s.pointer_valid) p.flags |= kPointerValid;
  p.x = s.x;
  p.y = s.y;
  p.scroll_dx = s.scroll_dx;
  p.scroll_dy = s.scroll_dy;
  SendPacket(p, to, key);
}

bool TouchSender::SendKey(const KeyMessage& m) {
  if (!running_) return false;
  sockaddr_in6 to;
  Key key;
  Packet p;
  {
    std::lock_guard lock(mu_);
    if (!enabled_ || !target_ok_ || agent_nonce_ == 0 || NowMs() - last_pong_ms_ > kAliveMs || !keyboard_supported_) {
      key_held_ = {};
      return false;
    }
    to = target_;
    key = key_;
    p.agent_nonce = agent_nonce_;
    key_held_ = m.held;
    last_key_ms_ = NowMs();
  }
  p.type = PacketType::Key;
  p.buttons = m.key;
  p.click_count = m.flags;
  p.set_key_bitmap(m.held);
  return SendPacket(p, to, key) != 0;
}

// mu_ held. A display list from the agent we are talking to (signed with the pairing key, for our
// session and the agent nonce of its Pongs).
void TouchSender::HandleDisplayList(const std::uint8_t* data, std::size_t size) {
  DisplayList l;
  if (!DecodeDisplayList(data, size, key_, l)) {
    if (!warned_bad_packet_) {
      warned_bad_packet_ = true;
      spdlog::warn("Touch: display list from {} failed the signature check ({} bytes)", target_ip_, size);
    }
    return;
  }
  if (l.session != CurrentSession() || agent_nonce_ == 0 || l.agent_nonce != agent_nonce_) return;
  if (l.version == list_version_ && l.displays == displays_) return;
  displays_ = std::move(l.displays);
  list_version_ = l.version;
  std::string text;
  for (const auto& d : displays_) {
    text += fmt::format(" | {} \"{}\" {}x{} pt{}{}{}", d.id, d.name, d.w, d.h, d.builtin ? " built-in" : "",
                        d.main ? " main" : "", d.mirrors ? fmt::format(" mirrors {}", d.mirrors) : std::string());
  }
  spdlog::info("Touch: Mac displays (list v{}): {}{}", list_version_, displays_.size(), text);
  RecomputeTargetLocked();
}

void TouchSender::Worker() {
  std::int64_t next_ping = 0;
  std::uint8_t buf[kMaxDisplayListSize + 64];
  while (running_) {
    const std::int64_t now = NowMs();
    const bool urgent = ping_now_.exchange(false);  // checked at least every 200 ms (select below)
    if (list_request_.exchange(false)) {
      sockaddr_in6 to;
      Key key;
      Packet p;
      bool send = false;
      {
        std::lock_guard lock(mu_);
        send = enabled_ && target_ok_ && agent_nonce_ != 0;
        to = target_;
        key = key_;
        p.agent_nonce = agent_nonce_;
        last_list_request_ms_ = now;
      }
      p.type = PacketType::ListRequest;
      if (send) SendPacket(p, to, key);
    }
    {  // Key keep-alive: the held-key bitmap again every 100 ms while keys are down.
      sockaddr_in6 to;
      Key key;
      Packet p;
      bool send = false;
      {
        std::lock_guard lock(mu_);
        bool any = false;
        for (auto b : key_held_) any = any || b != 0;
        if (any && now - last_key_ms_ >= kKeyKeepaliveMs) {
          if (enabled_ && target_ok_ && agent_nonce_ != 0 && now - last_pong_ms_ <= kAliveMs && keyboard_supported_) {
            send = true;
            to = target_;
            key = key_;
            p.agent_nonce = agent_nonce_;
            p.set_key_bitmap(key_held_);
            last_key_ms_ = now;
          } else {
            key_held_ = {};  // the agent is gone: it releases on its own after 500 ms
          }
        }
      }
      p.type = PacketType::Key;
      if (send) SendPacket(p, to, key);
    }
    if (now >= next_ping || urgent) {
      next_ping = now + kPingIntervalMs;
      sockaddr_in6 to;
      Key key;
      bool send = false;
      std::uint32_t target = 0;
      float rtt = 0;
      {
        std::lock_guard lock(mu_);
        send = enabled_ && target_ok_ && !NormalizePairingCode(code_).empty();
        to = target_;
        key = key_;
        target = effective_;
        if (agent_nonce_ != 0 && now - last_pong_ms_ <= kAliveMs) rtt = static_cast<float>(rtt_ms_);
      }
      if (send) {
        Packet p;
        p.type = PacketType::Ping;
        p.set_target_display(target);  // the Pong reports the size of this display
        p.set_ping_rtt_ms(rtt);        // shown in the Mac menu bar app (0 = not connected yet)
        const std::uint32_t seq = SendPacket(p, to, key);
        std::lock_guard lock(mu_);
        if (seq) {
          pings_[seq] = PingInfo{now, target};
          while (pings_.size() > 8) pings_.erase(pings_.begin());
          if (!logged_first_ping_) {
            logged_first_ping_ = true;
            spdlog::info("Touch: sending Ping to {} UDP {} every {} ms", target_ip_, port_, kPingIntervalMs);
          }
        }
        // Silence diagnostics: first after 5 unanswered pings, then every 30 s.
        const bool alive = agent_nonce_ != 0 && now - last_pong_ms_ <= kAliveMs;
        if (alive) {
          unanswered_ = 0;
        } else {
          ++unanswered_;
          if (agent_nonce_ != 0 && !logged_lost_) {
            logged_lost_ = true;
            spdlog::warn("Touch: mac-touch-agent at {} stopped answering", target_ip_);
          }
          if (unanswered_ >= 5 && now >= next_warn_ms_) {
            next_warn_ms_ = now + 30000;
            spdlog::warn("Touch: no Pong from {} after {} Pings. Check on the Mac: mac-touch-agent running "
                         "(\"Listening on UDP {}\"), same pairing code, Local Network / firewall allowed",
                         target_ip_, unanswered_, port_);
          }
        }
      }
    }
    fd_set rd;
    FD_ZERO(&rd);
    FD_SET(sock_, &rd);
    timeval tv{0, 50000};  // 50 ms: Key keep-alives every 100 ms
    if (select(0, &rd, nullptr, nullptr, &tv) <= 0) continue;
    sockaddr_in6 from{};
    int fromlen = sizeof(from);
    const int n = recvfrom(sock_, reinterpret_cast<char*>(buf), sizeof(buf), 0, reinterpret_cast<sockaddr*>(&from), &fromlen);
    if (n == SOCKET_ERROR && WSAGetLastError() == WSAECONNRESET) {
      // ICMP "port unreachable" for an earlier Ping: the Mac is reachable but nothing listens.
      std::lock_guard lock(mu_);
      if (!warned_unreachable_) {
        warned_unreachable_ = true;
        spdlog::warn("Touch: {} answered \"port unreachable\" for UDP {}: mac-touch-agent is not running there "
                     "(or uses another --port)",
                     target_ip_, port_);
      }
      continue;
    }
    if (n <= 0) continue;
    std::lock_guard lock(mu_);
    Packet p;
    // Only the configured agent address may answer.
    if (!target_ok_ || std::memcmp(&from.sin6_addr, &target_.sin6_addr, sizeof(in6_addr)) != 0) {
      if (!warned_other_source_) {
        warned_other_source_ = true;
        char text[INET6_ADDRSTRLEN] = {};
        inet_ntop(AF_INET6, &from.sin6_addr, text, sizeof(text));
        spdlog::warn("Touch: ignored a reply from {} (expected {})", text, target_ip_);
      }
      continue;
    }
    if (n >= 4 && std::memcmp(buf, "MTL2", 4) == 0) {
      HandleDisplayList(buf, static_cast<std::size_t>(n));
      continue;
    }
    if (!Decode(buf, static_cast<std::size_t>(n), key_, p)) {
      if (!warned_bad_packet_) {
        warned_bad_packet_ = true;
        spdlog::warn("Touch: reply from {} failed the signature check ({} bytes): pairing codes differ?", target_ip_, n);
      }
      continue;
    }
    if (p.type != PacketType::Pong || p.session != CurrentSession()) continue;
    auto it = pings_.find(p.seq);
    if (it == pings_.end()) continue;  // not a reply to one of our recent pings
    const bool first = agent_nonce_ == 0 || agent_nonce_ != p.agent_nonce;
    const PingInfo ping = it->second;
    rtt_ms_ = static_cast<double>(NowMs() - ping.sent_ms);
    pings_.erase(it);
    if (first && agent_nonce_ != 0) {  // agent restarted: its list version starts again
      displays_.clear();
      list_version_ = 0;
    }
    agent_nonce_ = p.agent_nonce;
    last_pong_ms_ = NowMs();
    target_supported_ = (p.flags & kTargetEcho) != 0;
    const bool paused = (p.flags & kAgentPaused) != 0;
    if (paused != agent_paused_ && !first)
      spdlog::info("Touch: touch / pen control {} on the Mac", paused ? "paused" : "resumed");
    agent_paused_ = paused;
    const bool keys = (p.flags & kKeyboardCapable) != 0;
    if (keys != keyboard_supported_ || first)
      spdlog::info("Touch: agent {} keyboard input", keys ? "accepts" : "does not accept (MacTouchAgent 1.4+ needed for)");
    keyboard_supported_ = keys;
    // A Pong for a Ping sent before the target changed describes another display: keep the
    // connection alive but take the size only from an answer for the current target.
    const bool size_matches = ping.target == effective_ || !target_supported_;
    const bool size_changed = size_matches && (p.display_w != display_w_ || p.display_h != display_h_);
    if (size_matches) {
      display_w_ = p.display_w;
      display_h_ = p.display_h;
      if (target_supported_) chosen_display_ = p.chosen_display();
    }
    if (target_supported_ && p.list_version() != list_version_ && NowMs() - last_list_request_ms_ > 500)
      list_request_ = true;
    unanswered_ = 0;
    logged_lost_ = false;
    if (first)
      spdlog::info("Touch: mac-touch-agent connected at {} (display {}x{} pt, rtt {:.1f} ms)", target_ip_, display_w_,
                   display_h_, rtt_ms_);
    else if (size_changed)
      spdlog::info("Touch: Mac target display is now {} ({}x{} pt)", chosen_display_, display_w_, display_h_);
  }
}

}  // namespace mar::input
