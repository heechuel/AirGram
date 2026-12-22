// MVP 6 keyboard forwarding (docs/mvp6-keyboard-design.md): scan code -> kVK table, Ctrl <-> Command
// swap, the 한/영 key in its three modes, held-key bookkeeping and automatic release, the golden Key
// packet shared with the Swift agent tests, and a loopback run (Key packets only to an agent that
// announces kKeyboardCapable, keep-alives while keys are held).
#include <winsock2.h>
#include <ws2tcpip.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "input/keyboard_map.h"
#include "input/touch_protocol.h"
#include "input/touch_sender.h"

using namespace mar::input;

// The golden Key packet (printed as "golden key"; also in TouchCoreTests.goldenKeyPacket). Key:
// KeyFromMaster(00 01 .. 1f), as in touch_test.cpp.
#define GOLDEN_KEY_PACKET "4d5441320501000088776655443322112b0000003018ebf828fa4b1aeef9c419d5e2bfca0a29a818a99666e0d5859d7d8d0c78b9d3bd65fe7fc8e2ed6c46f58f3046e02e0d724f6e7c4d10703a031dc0"

namespace {

int failures = 0;
void check(bool c, const char* what) {
  if (!c) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
  }
}

std::string Hex(const std::uint8_t* p, std::size_t n) {
  static const char* d = "0123456789abcdef";
  std::string s;
  for (std::size_t i = 0; i < n; ++i) {
    s += d[p[i] >> 4];
    s += d[p[i] & 15];
  }
  return s;
}

constexpr std::uint32_t VK_A = 'A', VK_HANGUL_ = 0x15, VK_HANJA_ = 0x19, VK_RMENU_ = 0xA5, VK_LCTRL = 0xA2;

KeyInput Down(std::uint16_t scan, bool ext = false, std::uint32_t vk = 0) { return {vk, scan, ext, true, false}; }
KeyInput Repeat(std::uint16_t scan, bool ext = false, std::uint32_t vk = 0) { return {vk, scan, ext, true, true}; }
KeyInput Up(std::uint16_t scan, bool ext = false, std::uint32_t vk = 0) { return {vk, scan, ext, false, false}; }

bool HeldOnly(const KeyBitmap& b, std::initializer_list<int> keys) {
  KeyBitmap want{};
  for (int k : keys) want[k >> 3] |= static_cast<std::uint8_t>(1u << (k & 7));
  return b == want;
}

void TestMap() {
  struct Case {
    std::uint16_t scan;
    bool ext;
    int kvk;
    const char* name;
  };
  const Case cases[] = {
      {0x1E, false, 0x00, "A"},          {0x1F, false, 0x01, "S"},         {0x10, false, 0x0C, "Q"},
      {0x2C, false, 0x06, "Z"},          {0x32, false, 0x2E, "M"},         {0x02, false, 0x12, "1"},
      {0x0B, false, 0x1D, "0"},          {0x0C, false, 0x1B, "-"},         {0x0D, false, 0x18, "="},
      {0x0E, false, 0x33, "Backspace"},  {0x0F, false, 0x30, "Tab"},       {0x1C, false, 0x24, "Enter"},
      {0x01, false, 0x35, "Esc"},        {0x39, false, 0x31, "Space"},     {0x29, false, 0x32, "`"},
      {0x2B, false, 0x2A, "\\"},         {0x27, false, 0x29, ";"},         {0x28, false, 0x27, "'"},
      {0x1A, false, 0x21, "["},          {0x1B, false, 0x1E, "]"},         {0x33, false, 0x2B, ","},
      {0x34, false, 0x2F, "."},          {0x35, false, 0x2C, "/"},         {0x3A, false, 0x39, "CapsLock"},
      {0x3B, false, 0x7A, "F1"},         {0x3C, false, 0x78, "F2"},        {0x3D, false, 0x63, "F3"},
      {0x3E, false, 0x76, "F4"},         {0x3F, false, 0x60, "F5"},        {0x44, false, 0x6D, "F10"},
      {0x57, false, 0x67, "F11"},        {0x58, false, 0x6F, "F12"},       {0x2A, false, 0x38, "LShift"},
      {0x36, false, 0x3C, "RShift"},     {0x38, false, 0x3A, "LAlt"},      {0x38, true, 0x3D, "RAlt"},
      {0x48, true, 0x7E, "Up"},          {0x50, true, 0x7D, "Down"},       {0x4B, true, 0x7B, "Left"},
      {0x4D, true, 0x7C, "Right"},       {0x47, true, 0x73, "Home"},       {0x4F, true, 0x77, "End"},
      {0x49, true, 0x74, "PgUp"},        {0x51, true, 0x79, "PgDn"},       {0x53, true, 0x75, "Delete"},
      {0x52, true, 0x72, "Insert=Help"}, {0x1C, true, 0x4C, "KP Enter"},   {0x35, true, 0x4B, "KP /"},
      {0x47, false, 0x59, "KP 7"},       {0x52, false, 0x52, "KP 0"},      {0x53, false, 0x41, "KP ."},
      {0x37, false, 0x43, "KP *"},       {0x4A, false, 0x4E, "KP -"},      {0x4E, false, 0x45, "KP +"},
      {0x45, true, 0x47, "NumLock"},     {0x56, false, 0x0A, "ISO \\"},    {0x7D, false, 0x5D, "JIS Yen"},
      {0x5B, true, -1, "LWin"},          {0x5C, true, -1, "RWin"},         {0x5D, true, -1, "Apps"},
      {0x37, true, -1, "PrintScreen"},   {0x45, false, -1, "Pause"},       {0x46, false, -1, "ScrollLock"},
      {0x2A, true, -1, "fake shift"},    {0x20, true, -1, "Mute"},         {0xF2, false, -1, "한/영 scan"},
  };
  for (const auto& c : cases) {
    char what[96];
    std::snprintf(what, sizeof(what), "map %s", c.name);
    check(MapScanCode(c.scan, c.ext, true) == c.kvk, what);
  }
  // Every mapped plain / extended key is a distinct kVK below 128.
  bool seen[128] = {};
  bool ok = true;
  for (int ext = 0; ext < 2; ++ext)
    for (int sc = 0; sc < 256; ++sc) {
      if (sc == 0x1D || sc == 0x38 || sc == 0x2A || sc == 0x36) continue;  // modifiers checked below
      const int k = MapScanCode(static_cast<std::uint16_t>(sc), ext != 0, true);
      if (k < 0) continue;
      if (k >= 128 || seen[k]) ok = false;
      if (k < 128) seen[k] = true;
    }
  check(ok, "table maps to distinct kVK codes");
  // Swap.
  check(MapScanCode(0x1D, false, true) == kvk::kCommand, "swap: LCtrl -> Command");
  check(MapScanCode(0x1D, true, true) == kvk::kRightCommand, "swap: RCtrl -> right Command");
  check(MapScanCode(0x1D, false, false) == kvk::kControl, "no swap: LCtrl -> Control");
  check(MapScanCode(0x1D, true, false) == kvk::kRightControl, "no swap: RCtrl -> right Control");
  check(MapScanCode(0x38, false, false) == kvk::kOption, "Alt -> Option either way");
  check(IsModifierKey(kvk::kCommand) && IsModifierKey(kvk::kRightShift) && !IsModifierKey(kvk::kCapsLock) &&
            !IsModifierKey(0x00),
        "modifier keys");
  check(HangulModeFromString("caps_lock") == HangulMode::CapsLock &&
            HangulModeFromString("mac_switch") == HangulMode::MacSwitch &&
            HangulModeFromString("right_command") == HangulMode::RightCommand &&
            HangulModeFromString("cmd_space") == HangulMode::CmdSpace &&
            HangulModeFromString("option_space") == HangulMode::OptionSpace &&
            HangulModeFromString("shift_space") == HangulMode::ShiftSpace &&
            HangulModeFromString("bogus") == HangulMode::CtrlSpace && std::string(ToString(HangulMode::MacSwitch)) == "mac_switch",
        "hangul mode strings");
}

void TestState() {
  KeyMapOptions opt;  // swap on, Ctrl+Space, right Alt = 한/영
  {
    KeyboardState ks;
    auto m = ks.OnKey(Down(0x1D, false, VK_LCTRL), opt);  // Ctrl -> Command
    check(m.size() == 1 && m[0].key == kvk::kCommand && m[0].flags == (kKeyEvent | kKeyDown) &&
              HeldOnly(m[0].held, {kvk::kCommand}),
          "Ctrl down = Command down");
    m = ks.OnKey(Down(0x2E, false, 'C'), opt);
    check(m.size() == 1 && m[0].key == 0x08 && HeldOnly(m[0].held, {kvk::kCommand, 0x08}), "Cmd+C held");
    m = ks.OnKey(Repeat(0x2E, false, 'C'), opt);
    check(m.size() == 1 && m[0].flags == (kKeyEvent | kKeyDown | kKeyRepeat) && m[0].key == 0x08, "auto-repeat");
    m = ks.OnKey(Up(0x2E, false, 'C'), opt);
    check(m.size() == 1 && m[0].flags == kKeyEvent && m[0].key == 0x08 && HeldOnly(m[0].held, {kvk::kCommand}),
          "C up");
    // The swap changes while Ctrl is held: released as the Command it was pressed as.
    KeyMapOptions noswap = opt;
    noswap.swap_ctrl_cmd = false;
    m = ks.OnKey(Up(0x1D, false, VK_LCTRL), noswap);
    check(m.size() == 1 && m[0].key == kvk::kCommand && !ks.any_held(), "release as pressed (swap changed)");
    m = ks.OnKey(Up(0x1E, false, VK_A), opt);
    check(m.empty(), "release of a key never sent: nothing");
    m = ks.OnKey(Down(0x5B, true, 0x5B), opt);
    check(m.empty() && !ks.any_held(), "Windows key not forwarded");
    m = ks.OnKey(Down(0x2A, false), opt);
    check(m.size() == 1 && m[0].key == kvk::kShift, "Shift down");
    check(ks.Keepalive() == KeyMessage{0, 0, m[0].held}, "keep-alive repeats the bitmap");
    m = ks.ReleaseAll();
    check(m.size() == 1 && m[0].flags == kKeyReleaseAll && HeldOnly(m[0].held, {}) && !ks.any_held(), "release all");
    check(ks.ReleaseAll().empty(), "release all twice: nothing more");
    m = ks.OnKey(Up(0x2A, false), opt);
    check(m.empty(), "up after release all: nothing");
    m = ks.OnKey(Repeat(0x1E, false, VK_A), opt);
    check(m.size() == 1 && m[0].flags == (kKeyEvent | kKeyDown) && m[0].key == 0x00, "repeat of unheld key = press");
  }
  {  // Two physical keys, one kVK: the kVK stays down until both are up.
    KeyboardState ks;
    ks.OnKey(Down(0x1D, false), opt);
    ks.OnKey(Down(0x1D, false), opt);
    KeyMapOptions noswap = opt;
    noswap.swap_ctrl_cmd = false;
    auto m = ks.OnKey(Down(0x1D, true), noswap);  // right Ctrl -> right Control
    check(m.size() == 1 && m[0].key == kvk::kRightControl, "right Control");
    ks.OnKey(Up(0x1D, true), noswap);
    check(ks.held(kvk::kCommand) && !ks.held(kvk::kRightControl), "left still Command");
  }
  {  // 한/영: Ctrl+Space
    KeyboardState ks;
    auto m = ks.OnKey(Down(0xF2, false, VK_HANGUL_), opt);
    check(m.size() == 4 && m[0].key == kvk::kControl && m[0].flags == (kKeyEvent | kKeyDown) &&
              m[1].key == kvk::kSpace && HeldOnly(m[1].held, {kvk::kControl, kvk::kSpace}) &&
              m[2].key == kvk::kSpace && m[2].flags == kKeyEvent && m[3].key == kvk::kControl &&
              m[3].flags == kKeyEvent && !ks.any_held(),
          "한/영 -> Control+Space (real Control despite the swap)");
    check(ks.OnKey(Repeat(0xF2, false, VK_HANGUL_), opt).empty(), "한/영 repeat: nothing");
    check(ks.OnKey(Up(0xF2, false, VK_HANGUL_), opt).empty(), "한/영 up: nothing");
    check(ks.hangul_seen(), "한/영 seen");
    // Right Alt reported as VK_HANGUL (Korean layout) and as VK_RMENU (other layouts).
    m = ks.OnKey(Down(0x38, true, VK_HANGUL_), opt);
    check(m.size() == 4, "right Alt (VK_HANGUL) = 한/영");
    m = ks.OnKey(Down(0x38, true, VK_RMENU_), opt);
    check(m.size() == 4, "right Alt (VK_RMENU) = 한/영");
    KeyMapOptions ropt = opt;
    ropt.right_alt_hangul = false;
    m = ks.OnKey(Down(0x38, true, VK_HANGUL_), ropt);
    check(m.size() == 1 && m[0].key == kvk::kRightOption, "right Alt option off: right Option");
    m = ks.OnKey(Up(0x38, true, VK_HANGUL_), ropt);
    check(m.size() == 1 && m[0].key == kvk::kRightOption && !ks.any_held(), "right Option up");
    m = ks.OnKey(Down(0x00, false, VK_HANGUL_), ropt);
    check(m.size() == 4, "dedicated VK_HANGUL is 한/영 even with the right Alt option off");
    // Swap off and the user's Control held: keep it, send only Space.
    KeyMapOptions noswap = opt;
    noswap.swap_ctrl_cmd = false;
    ks.OnKey(Down(0x1D, false), noswap);
    m = ks.OnKey(Down(0xF2, false, VK_HANGUL_), noswap);
    check(m.size() == 2 && m[0].key == kvk::kSpace && m[1].key == kvk::kSpace && ks.held(kvk::kControl),
          "한/영 with Control held: Space only");
    check(ks.OnKey(Down(0xF1, false, VK_HANJA_), opt).empty(), "한자 key ignored");
  }
  {  // 한/영: CapsLock and Mac switch
    KeyboardState ks;
    KeyMapOptions caps = opt;
    caps.hangul = HangulMode::CapsLock;
    auto m = ks.OnKey(Down(0xF2, false, VK_HANGUL_), caps);
    check(m.size() == 2 && m[0].key == kvk::kCapsLock && (m[0].flags & kKeyDown) && m[1].key == kvk::kCapsLock &&
              !(m[1].flags & kKeyDown) && !ks.any_held(),
          "한/영 -> CapsLock tap");
    KeyMapOptions mac = opt;
    mac.hangul = HangulMode::MacSwitch;
    ks.OnKey(Down(0x2A, false), mac);
    m = ks.OnKey(Down(0xF2, false, VK_HANGUL_), mac);
    check(m.size() == 1 && m[0].flags == kKeyInputSource && HeldOnly(m[0].held, {kvk::kShift}),
          "한/영 -> input source switch (no key, bitmap kept)");
  }
  {  // 한/영: the other Mac shortcuts (real Mac keys, whatever the swap)
    struct ModeCase {
      HangulMode mode;
      std::uint8_t mod;
      const char* name;
    };
    for (const auto& c : {ModeCase{HangulMode::CmdSpace, kvk::kCommand, "Command+Space"},
                          ModeCase{HangulMode::OptionSpace, kvk::kOption, "Option+Space"},
                          ModeCase{HangulMode::ShiftSpace, kvk::kShift, "Shift+Space"}}) {
      KeyboardState ks;
      KeyMapOptions o = opt;
      o.hangul = c.mode;
      auto m = ks.OnKey(Down(0xF2, false, VK_HANGUL_), o);
      check(m.size() == 4 && m[0].key == c.mod && (m[0].flags & kKeyDown) && m[1].key == kvk::kSpace &&
                HeldOnly(m[1].held, {c.mod, kvk::kSpace}) && m[2].key == kvk::kSpace && m[3].key == c.mod &&
                !(m[3].flags & kKeyDown) && !ks.any_held(),
            c.name);
    }
    KeyboardState ks;
    KeyMapOptions rc = opt;
    rc.hangul = HangulMode::RightCommand;
    auto m = ks.OnKey(Down(0x38, true, VK_HANGUL_), rc);
    check(m.size() == 2 && m[0].key == kvk::kRightCommand && m[0].flags == (kKeyEvent | kKeyDown) &&
              HeldOnly(m[0].held, {kvk::kRightCommand}) && m[1].key == kvk::kRightCommand &&
              m[1].flags == kKeyEvent && !ks.any_held(),
          "한/영 -> right Command tap");
    // Command held by the user (Ctrl with the swap) + Command+Space mode: Command stays held.
    KeyMapOptions cs = opt;
    cs.hangul = HangulMode::CmdSpace;
    ks.OnKey(Down(0x1D, false), cs);
    m = ks.OnKey(Down(0xF2, false, VK_HANGUL_), cs);
    check(m.size() == 2 && m[0].key == kvk::kSpace && ks.held(kvk::kCommand), "Command+Space with Command held");
  }
  {  // 한/영 debounce: one physical press reported twice (VK_HANGUL and right Alt) switches once
    KeyboardState ks;
    auto in = Down(0x38, true, VK_HANGUL_);
    in.time_ms = 1000;
    check(ks.OnKey(in, opt).size() == 4, "first 한/영 press");
    auto dup = Down(0x38, true, VK_RMENU_);
    dup.time_ms = 1010;
    check(ks.OnKey(dup, opt).empty(), "same press reported again within 150 ms: ignored");
    auto next = Down(0x38, true, VK_HANGUL_);
    next.time_ms = 1400;
    check(ks.OnKey(next, opt).size() == 4, "next press after 150 ms");
    auto wrap = Down(0x38, true, VK_HANGUL_);
    wrap.time_ms = 0xFFFFFFF0u;  // GetMessageTime wraps after 49.7 days
    check(ks.OnKey(wrap, opt).size() == 4, "far later (wrapped clock)");
  }
}

void TestPacket() {
  KeyBytes master{};
  for (int i = 0; i < 32; ++i) master[i] = static_cast<std::uint8_t>(i);
  const Key key = KeyFromMaster(master);
  KeyboardState ks;
  KeyMapOptions opt;
  ks.OnKey(Down(0x1D), opt);                   // Command
  const auto m = ks.OnKey(Down(0x2E), opt);    // C
  check(m.size() == 1, "Cmd+C message");
  Packet p;
  p.type = PacketType::Key;
  p.buttons = m[0].key;
  p.click_count = m[0].flags;
  p.session = 0x1122334455667788ULL;
  p.agent_nonce = 0x99AABBCCDDEEFF00ULL;
  p.seq = 43;
  p.set_key_bitmap(m[0].held);
  const Wire w = Encode(p, key).value();
  std::printf("golden key %s\n", Hex(w.data(), w.size()).c_str());
  check(Hex(w.data(), 20) == "4d5441320501000088776655443322112b000000", "key header: type 5, dir 1, session, seq");
  // The key code (0x08 = C) and the bitmap are encrypted: the 1.x clear body does not appear.
  check(Hex(w.data(), w.size()).find("00010000000080") == std::string::npos, "key body encrypted");
  check(Hex(w.data(), w.size()) == GOLDEN_KEY_PACKET, "golden key packet (same bytes as the Swift agent)");
  Packet q;
  check(Decode(w.data(), w.size(), key, q) && q.type == PacketType::Key && q.key_code() == 0x08 &&
            q.key_flags() == (kKeyEvent | kKeyDown) && q.key_bitmap() == m[0].held,
        "key packet round trip");
  // Bit patterns that are NaNs as floats survive (signalling NaN 0x7F800001, quiet NaN 0xFFFFFFFF).
  KeyBitmap odd{};
  const std::uint8_t pattern[16] = {0x01, 0x00, 0x80, 0x7F, 0xFF, 0xFF, 0xFF, 0xFF,
                                    0x00, 0x00, 0xC0, 0xFF, 0x01, 0x00, 0x80, 0xFF};
  std::memcpy(odd.data(), pattern, 16);
  p.set_key_bitmap(odd);
  const Wire w2 = Encode(p, key).value();

  check(Decode(w2.data(), w2.size(), key, q) && q.key_bitmap() == odd, "NaN bit patterns read back");
}

// Minimal agent on 127.0.0.1: answers Pings (optionally with kKeyboardCapable) and records Keys.
struct KeyAgent {
  SOCKET s = INVALID_SOCKET;
  std::uint16_t port = 0;
  Key key;
  bool keyboard = true;
  std::atomic<bool> stop{false};
  std::mutex mu;
  std::vector<Packet> keys;
  std::uint32_t out_seq = 0;

  explicit KeyAgent(const char* code) : key(DeriveKey(code)) {
    s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a));
    int len = sizeof(a);
    getsockname(s, reinterpret_cast<sockaddr*>(&a), &len);
    port = ntohs(a.sin_port);
  }
  ~KeyAgent() { closesocket(s); }

  void Serve() {
    std::uint8_t buf[128];
    while (!stop) {
      fd_set rd;
      FD_ZERO(&rd);
      FD_SET(s, &rd);
      timeval tv{0, 20000};
      if (select(0, &rd, nullptr, nullptr, &tv) <= 0) continue;
      sockaddr_storage from{};
      int fl = sizeof(from);
      const int n = recvfrom(s, reinterpret_cast<char*>(buf), sizeof(buf), 0, reinterpret_cast<sockaddr*>(&from), &fl);
      Packet p;
      if (n <= 0 || !Decode(buf, static_cast<std::size_t>(n), key, p)) continue;
      if (p.type == PacketType::Ping) {
        Packet r;
        r.type = PacketType::Pong;
        r.session = p.session;
        r.seq = p.seq;
        r.agent_nonce = 0x1234;
        r.flags = static_cast<std::uint8_t>(kTargetEcho | (keyboard ? kKeyboardCapable : 0));
        r.display_w = 1470;
        r.display_h = 956;
        r.wire_seq = ++out_seq;
        const Wire w = Encode(r, key).value();
        sendto(s, reinterpret_cast<const char*>(w.data()), static_cast<int>(w.size()), 0,
               reinterpret_cast<sockaddr*>(&from), fl);
      } else if (p.type == PacketType::Key) {
        std::lock_guard lock(mu);
        keys.push_back(p);
      }
    }
  }
};

bool WaitConnected(TouchSender& sender) {
  for (int i = 0; i < 300; ++i) {
    if (sender.status().state == TouchSender::State::Connected) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return false;
}

void TestLoopback() {
  const char* code = "WXYZ-2345-6789";
  {  // An agent without keyboard support never gets Key packets.
    KeyAgent agent(code);
    agent.keyboard = false;
    std::thread serve([&] { agent.Serve(); });
    TouchSender sender;
    check(sender.Start(), "sender socket");
    sender.Configure(true, agent.port, code);
    sender.SetTarget("127.0.0.1");
    check(WaitConnected(sender), "connected (old agent)");
    check(!sender.status().keyboard_supported, "old agent: keyboard not supported");
    KeyboardState ks;
    const auto m = ks.OnKey(Down(0x1E), KeyMapOptions{});
    check(!sender.SendKey(m[0]), "old agent: SendKey refused");
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    sender.Stop();
    agent.stop = true;
    serve.join();
    check(agent.keys.empty(), "old agent: no Key packet sent");
  }
  {
    KeyAgent agent(code);
    std::thread serve([&] { agent.Serve(); });
    TouchSender sender;
    check(sender.Start(), "sender socket");
    sender.Configure(true, agent.port, code);
    sender.SetTarget("127.0.0.1");
    check(WaitConnected(sender), "connected (keyboard agent)");
    check(sender.status().keyboard_supported, "agent announces keyboard support");
    KeyboardState ks;
    const auto m = ks.OnKey(Down(0x1E), KeyMapOptions{});
    check(sender.SendKey(m[0]), "SendKey accepted");
    std::this_thread::sleep_for(std::chrono::milliseconds(450));  // ~4 keep-alives
    for (const auto& r : ks.ReleaseAll()) sender.SendKey(r);
    std::this_thread::sleep_for(std::chrono::milliseconds(250));  // no keep-alive after the release
    sender.Stop();
    agent.stop = true;
    serve.join();
    std::lock_guard lock(agent.mu);
    int keepalives = 0, after_release = 0;
    bool released = false;
    for (const auto& p : agent.keys) {
      if (released) ++after_release;
      if (p.key_flags() == 0) ++keepalives;
      if (p.key_flags() & kKeyReleaseAll) released = true;
    }
    std::printf("loopback: %zu Key packets, %d keep-alives, %d after release\n", agent.keys.size(), keepalives,
                after_release);
    check(!agent.keys.empty() && agent.keys[0].key_code() == 0x00 && agent.keys[0].agent_nonce == 0x1234 &&
              agent.keys[0].key_flags() == (kKeyEvent | kKeyDown),
          "first Key = A down with the agent nonce");
    check(keepalives >= 2 && keepalives <= 6, "keep-alives every ~100 ms while A is held");
    check(released && after_release == 0, "release all, then silence");
    bool seq_ok = true;
    for (std::size_t i = 1; i < agent.keys.size(); ++i) seq_ok = seq_ok && agent.keys[i].seq > agent.keys[i - 1].seq;
    check(seq_ok, "Key seq increases");
  }
}

}  // namespace

int main() {
  WSADATA wsa{};
  WSAStartup(MAKEWORD(2, 2), &wsa);
  TestMap();
  TestState();
  TestPacket();
  TestLoopback();
  WSACleanup();
  if (failures) {
    std::fprintf(stderr, "%d failure(s)\n", failures);
    return 1;
  }
  std::printf("keyboard_test: all checks passed\n");
  return 0;
}
