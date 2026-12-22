// MVP 4 touch control: HMAC/SHA-256 vectors, packet encoding (golden packet shared with the Swift
// agent tests), letterbox normalization, gesture recognition, sender address parsing and a loopback
// handshake (Ping -> Pong -> State) over IPv4 and IPv6 with a fake agent.
#include <winsock2.h>
#include <ws2tcpip.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "input/gesture_engine.h"
#include "input/touch_protocol.h"
#include "input/touch_sender.h"
#include "input/video_geometry.h"
#include "protocol/airplay_server.h"

using namespace mar::input;

// Golden values shared with the Swift tests (mac-touch-agent/Tests/TouchCoreTests).
#define GOLDEN_TO_MAC "ab179a86590b026903ac39b35148810cca2e2c365b9487d69335dd5e15275e08"
#define GOLDEN_TO_WINDOWS "b279420aee590cc085a0fbd54bee144951e103c464f232b466f5dbf6fd4be22a"
#define GOLDEN_STATE "4d5441320101000088776655443322112a00000031f29fd07c5258b9f532bcf440d7884247b0b00d82a0fef59dee86fc21609ad80a4014f7a014bb3b7788c17c2a0feefbbf05c30cd24f527189188b36"
#define GOLDEN_PONG "4d5441320302000000ffeeddccbbaa9907000000d0e24e8e26a75f6f0ebbe770de44b8f095fec83ebbb356e33ab25cc4b0792becda096266f1efbb01cd7e7be43d332490e5a9f2dba5a074da07a17e6d"
#define GOLDEN_LIST \
  "4d544c320002000000ffeeddccbbaa99090000002a8c76992a5c413818634be4b6b7d2fd54ebe1233ad25ed405a12ca8454c4847f05013e98816c97411adfd16d14d4fd1bf17837ea1cd176fa6c6276e3e2219a7ece9def1c372598212a7f4e21250f88e4cc721dcadfb7fbdf7f76ac3082b1a77090170fe038720f72a2cc301afeb431dbe64463647b8fca2a12d96ef750f9ebefca3a3eb2840c114be646cb6e1b5feecc9957f3d2821e610c6f4b4b5c5048aea1620b70c93d0f87bb14fe621eec89c3e418e7a9881fbad3efdb98980b14fe5c53f4f6fcffb54059693746c5d1e412e9d3f19b305c987eb496949af99189ff4a08b20855e71255528a58082fb3c8e5f05554e7047b4db0b8836d4fa5bef74d1a7c1d7ce66c0357594a486da162e9ae2f0fab617360a6717039892"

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

std::vector<std::uint8_t> Bytes(const char* text) { return {text, text + std::strlen(text)}; }

void TestCrypto() {
  // RFC 4231 test case 1 and 2.
  std::uint8_t k1[20];
  std::memset(k1, 0x0b, sizeof(k1));
  auto m1 = Bytes("Hi There");
  check(Hex(HmacSha256(k1, sizeof(k1), m1.data(), m1.size()).value().data(), 32) ==
            "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7",
        "RFC 4231 case 1");
  auto k2 = Bytes("Jefe");
  auto m2 = Bytes("what do ya want for nothing?");
  check(Hex(HmacSha256(k2.data(), k2.size(), m2.data(), m2.size()).value().data(), 32) ==
            "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843",
        "RFC 4231 case 2");
  // FIPS 180-2 "abc".
  auto abc = Bytes("abc");
  check(Hex(Sha256(abc.data(), abc.size()).value().data(), 32) ==
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
        "SHA-256 abc");
  // PBKDF2-HMAC-SHA256 ("password", "salt"), 32 bytes.
  check(Hex(Pbkdf2Sha256("password", "salt", 1).value().data(), 32) ==
            "120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b",
        "PBKDF2-SHA256 c=1");
  check(Hex(Pbkdf2Sha256("password", "salt", 4096).value().data(), 32) ==
            "c5e478d59288c841aa530db6845c4c8d962893a001ce4e11a4963873aa98134a",
        "PBKDF2-SHA256 c=4096");
  // AES-256-GCM, McGrew & Viega test case 14: zero key, zero 12-byte IV, one zero block, no AAD.
  {
    const KeyBytes zk{};
    const std::uint8_t iv[12] = {};
    const std::uint8_t pt[16] = {};
    std::uint8_t ct[32];
    check(AesGcmSeal(zk, iv, nullptr, 0, pt, 16, ct) &&
              Hex(ct, 32) == "cea7403d4d606b6e074ec5d3baf39d18d0d1c8a799996bf0265b98b5d48ab919",
          "AES-256-GCM test case 14");
    std::uint8_t back[16];
    check(AesGcmOpen(zk, iv, nullptr, 0, ct, 32, back) && std::memcmp(back, pt, 16) == 0, "GCM open");
    ct[31] ^= 1;
    check(!AesGcmOpen(zk, iv, nullptr, 0, ct, 32, back), "GCM tag mismatch rejected");
  }

  check(NormalizePairingCode("abcd-efgh jkmn") == "ABCDEFGHJKMN", "pairing code normalized");
  check(DeriveKey("ABCD-EFGH-JKMN") == DeriveKey("abcdefghjkmn"), "key ignores case and dashes");
  check(DeriveKey("ABCD-EFGH-JKMN").valid, "key valid");
  check(DeriveKey("ABCD-EFGH-JKMN") != DeriveKey("ABCD-EFGH-JKMP"), "different code, different key");
  check(DeriveKey("ABCD-EFGH-JKMN").to_mac != DeriveKey("ABCD-EFGH-JKMN").to_windows, "direction keys differ");
  check(!DeriveKey("").valid, "empty code -> invalid key");
  check(!DeriveKey(" - ").valid, "blank code -> invalid key");
  // Golden derivation shared with the Swift tests (TouchCoreTests.goldenDerivation).
  const Key gk = DeriveKey("ABCD-EFGH-JKMN");
  std::printf("golden derive to_mac %s to_windows %s\n", Hex(gk.to_mac.data(), 32).c_str(),
              Hex(gk.to_windows.data(), 32).c_str());
  check(Hex(gk.to_mac.data(), 32) == GOLDEN_TO_MAC && Hex(gk.to_windows.data(), 32) == GOLDEN_TO_WINDOWS,
        "golden PBKDF2 derivation (same bytes as the Swift agent)");
}

// The key of the golden packets: KeyFromMaster(00 01 02 .. 1f), no PBKDF2 (fast, shared with Swift).
Key GoldenKey() {
  KeyBytes m{};
  for (int i = 0; i < 32; ++i) m[i] = static_cast<std::uint8_t>(i);
  return KeyFromMaster(m);
}

void TestPacket() {
  const Key key = GoldenKey();
  Packet p;
  p.type = PacketType::State;
  p.buttons = kLeft;
  p.click_count = 2;
  p.flags = kPointerValid;
  p.session = 0x1122334455667788ULL;
  p.agent_nonce = 0x99AABBCCDDEEFF00ULL;
  p.seq = 42;
  p.x = 0.25f;
  p.y = 0.75f;
  p.scroll_dx = -0.5f;
  p.scroll_dy = 0.125f;
  p.display_w = 1470;
  p.display_h = 956;
  const Wire w = Encode(p, key).value();
  std::printf("golden key to_mac %s\n", Hex(key.to_mac.data(), 32).c_str());
  std::printf("golden %s\n", Hex(w.data(), w.size()).c_str());
  check(w.size() == 80 && std::memcmp(w.data(), "MTA2", 4) == 0, "magic, size");
  check(Hex(w.data(), 20) == "4d5441320101000088776655443322112a000000", "clear header: type, dir, session, seq");
  check(Hex(w.data(), w.size()) == GOLDEN_STATE, "golden State packet (same bytes as the Swift agent)");
  // Nothing of the body is readable: the floats and the agent nonce do not appear.
  const std::string hex = Hex(w.data() + 20, 60);
  check(hex.find("0000803e") == std::string::npos && hex.find("00ffeeddccbbaa99") == std::string::npos,
        "body encrypted");

  Packet q;
  check(Decode(w.data(), w.size(), key, q), "decode own packet");
  check(q.type == p.type && q.buttons == p.buttons && q.click_count == 2 && q.flags == 1 && q.session == p.session &&
            q.agent_nonce == p.agent_nonce && q.seq == 42 && q.x == 0.25f && q.y == 0.75f && q.scroll_dx == -0.5f &&
            q.scroll_dy == 0.125f && q.display_w == 1470 && q.display_h == 956,
        "round trip fields");
  for (std::size_t i = 0; i < w.size(); ++i) {
    Wire t = w;
    t[i] ^= 0x01;
    if (Decode(t.data(), t.size(), key, q)) {
      check(false, "tampered byte accepted");
      break;
    }
  }
  check(!Decode(w.data(), w.size(), DeriveKey("ABCD-EFGH-JKMP"), q), "wrong key rejected");
  check(!Decode(w.data(), w.size() - 1, key, q), "short packet rejected");
  check(!Decode(w.data(), w.size(), Key{}, q), "invalid key rejected");
  // A Windows -> Mac packet relabelled as Mac -> Windows (or as a Pong) does not decrypt.
  Wire t = w;
  t[5] = kDirToWindows;
  check(!Decode(t.data(), t.size(), key, q), "direction byte bound");
  t = w;
  t[4] = 3;
  check(!Decode(t.data(), t.size(), key, q), "type bound");
  Key swapped = key;
  std::swap(swapped.to_mac, swapped.to_windows);
  check(!Decode(w.data(), w.size(), swapped, q), "direction keys not interchangeable");
  Packet bad = p;
  bad.type = static_cast<PacketType>(9);
  check(!Encode(bad, key), "unknown type not encoded");
  check(!Encode(p, Key{}), "invalid key: nothing encoded");
  // 1.x packets are refused.
  std::uint8_t old[56] = {'M', 'T', 'A', '1', 1};
  check(!Decode(old, sizeof(old), key, q), "MTA1 refused");

  // Pong: header id = agent nonce, seq = the agent's own counter; the Ping's session / seq inside.
  Packet pong;
  pong.type = PacketType::Pong;
  pong.session = p.session;
  pong.seq = 42;
  pong.agent_nonce = 0x99AABBCCDDEEFF00ULL;
  pong.wire_seq = 7;
  pong.flags = kTargetEcho | kKeyboardCapable;
  const Wire wo = Encode(pong, key).value();
  std::printf("golden pong %s\n", Hex(wo.data(), wo.size()).c_str());
  check(Hex(wo.data(), 20) == "4d5441320302000000ffeeddccbbaa9907000000", "Pong header: dir 2, nonce, own seq");
  check(Hex(wo.data(), wo.size()) == GOLDEN_PONG, "golden Pong packet (same bytes as the Swift agent)");
  check(Decode(wo.data(), wo.size(), key, q) && q.type == PacketType::Pong && q.session == p.session && q.seq == 42 &&
            q.wire_seq == 7 && q.agent_nonce == pong.agent_nonce && q.flags == (kTargetEcho | kKeyboardCapable),
        "Pong round trip");
}

void TestGeometry() {
  // 16:10 window, 16:9 video: bars top and bottom.
  VideoRect r = LetterboxRect(1920, 1200, 1920, 1080);
  check(r.left == 0 && r.top == 60 && r.width == 1920 && r.height == 1080, "letterbox 16:9 in 16:10");
  double x, y;
  check(NormalizeToVideo(r, 960, 600, x, y) && std::abs(x - 0.5) < 1e-9 && std::abs(y - 0.5) < 1e-9, "center");
  check(NormalizeToVideo(r, 0, 60, x, y) && x == 0 && y == 0, "top-left of picture");
  check(!NormalizeToVideo(r, 100, 30, x, y) && y == 0, "black bar outside, clamped");
  // Pillarbox: 4:3 window area for a 16:10 picture in a tall window.
  r = LetterboxRect(1000, 1000, 1600, 1000);
  check(r.left == 0 && r.top == 187 && r.width == 1000 && r.height == 625, "letterbox in square window");
  r = LetterboxRect(2000, 1000, 1000, 1000);
  check(r.left == 500 && r.width == 1000, "pillarbox");
  check(!LetterboxRect(0, 0, 0, 0).valid(), "empty window invalid");

  // Mac screen inside the stream: 1470x956 pt MacBook Air in a 1920x1080 picture -> side bars.
  const VideoRect pic{0, 60, 1920, 1080};
  VideoRect mac = FitAspect(pic, 1470, 956);
  check(std::abs(mac.height - 1080) < 1e-9 && std::abs(mac.width - 1080 * 1470.0 / 956) < 1e-6 &&
            std::abs(mac.left - (1920 - mac.width) / 2) < 1e-9,
        "narrower Mac screen: pillarbox inside the picture");
  mac = FitAspect(pic, 2560, 1080);
  check(mac.width == 1920 && mac.height < 1080 && mac.top > 60, "wider Mac screen: letterbox inside the picture");
  mac = FitAspect(pic, 1920, 1081);
  check(mac.width == 1920 && mac.height == 1080, "same aspect (<1%) unchanged");
  mac = FitAspect(pic, 0, 0);
  check(mac.width == 1920 && mac.height == 1080, "unknown Mac size unchanged");
}

// MVP 5: forward rotation (frame position -> position on the rotated picture), the inverse of
// UnrotateNormalized, written out independently for the tests.
void RotateForward(int rotation, double sx, double sy, double& u, double& v) {
  switch (rotation) {
    case 90: u = 1 - sy; v = sx; break;
    case 180: u = 1 - sx; v = 1 - sy; break;
    case 270: u = sy; v = 1 - sx; break;
    default: u = sx; v = sy; break;
  }
}

bool Near(double a, double b) { return std::abs(a - b) < 1e-6; }

void TestRotation() {
  // Scenario A (tested on an M1 MacBook): portrait 1080x1920 advertised, 1080x1920 stream and a
  // 1080x1920 pt Mac display, no receiver rotation. Window corners = Mac corners.
  {
    const int cw = 1080, ch = 1920;
    const double corners[4][4] = {{0, 0, 0, 0}, {1080, 0, 1, 0}, {0, 1920, 0, 1}, {1080, 1920, 1, 1}};
    for (const auto& c : corners) {
      const MacPoint m = MapClientToMac(cw, ch, 1080, 1920, 0, 1080, 1920, c[0], c[1]);
      check(m.valid && m.inside && Near(m.x, c[2]) && Near(m.y, c[3]), "portrait 1080x1920: corner exact");
    }
    // Same stream on a 1600x2560 gram (same 9:16 aspect after letterbox): corners still exact.
    const VideoRect pic = LetterboxRect(1600, 2560, 1080, 1920);
    const MacPoint m = MapClientToMac(1600, 2560, 1080, 1920, 0, 1080, 1920, pic.left + pic.width, pic.top + pic.height);
    check(m.inside && Near(m.x, 1) && Near(m.y, 1), "portrait on 1600x2560: bottom-right corner");
    // Two-finger scroll: fingers moving down the portrait screen -> +y (content follows the fingers).
    const MacPoint a = MapClientToMac(cw, ch, 1080, 1920, 0, 1080, 1920, 540, 900);
    const MacPoint b = MapClientToMac(cw, ch, 1080, 1920, 0, 1080, 1920, 540, 1000);
    check(b.y > a.y && Near(a.x, b.x), "portrait: scroll down stays down");
  }

  // Scenario B: a landscape stream drawn rotated into a portrait window, every rotation. Each Mac
  // corner is drawn somewhere on screen (forward rotation); touching there must give it back.
  for (int rot : {0, 90, 180, 270}) {
    const int cw = 1080, ch = 1920, sw = 1920, sh = 1080;
    int dw = 0, dh = 0;
    RotatedSize(rot, sw, sh, dw, dh);
    const VideoRect pic = LetterboxRect(cw, ch, dw, dh);
    const double mac_corners[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
    for (const auto& c : mac_corners) {
      double u = 0, v = 0;
      RotateForward(rot, c[0], c[1], u, v);
      const MacPoint m = MapClientToMac(cw, ch, sw, sh, rot, 1920, 1080, pic.left + u * pic.width, pic.top + v * pic.height);
      char what[96];
      std::snprintf(what, sizeof(what), "rotation %d: Mac corner (%.0f,%.0f) exact", rot, c[0], c[1]);
      check(m.valid && m.inside && Near(m.x, c[0]) && Near(m.y, c[1]), what);
    }
    // Gesture thresholds: the Mac x axis spans the frame width in screen pixels, whatever the turn.
    const MacPoint m = MapClientToMac(cw, ch, sw, sh, rot, 1920, 1080, cw / 2.0, ch / 2.0);
    const double scale = pic.width / dw;
    check(Near(m.px_w, sw * scale) && Near(m.px_h, sh * scale), "rotated: pixel size of the Mac axes");
    check(Near(m.x, 0.5) && Near(m.y, 0.5), "rotated: centre stays centre");
  }
  {
    // 90 deg: the top-left of the screen shows the frame's bottom-left (Mac (0,1)).
    const MacPoint m = MapClientToMac(1080, 1920, 1920, 1080, 90, 1920, 1080, 0, 0);
    check(Near(m.x, 0) && Near(m.y, 1), "rotation 90: screen top-left = Mac bottom-left");
    // Scroll on a 90-deg picture: fingers moving down the screen move right on the Mac (the frame's
    // x axis runs down the screen), so the content still follows the fingers.
    const MacPoint a = MapClientToMac(1080, 1920, 1920, 1080, 90, 1920, 1080, 540, 900);
    const MacPoint b = MapClientToMac(1080, 1920, 1920, 1080, 90, 1920, 1080, 540, 1000);
    check(b.x > a.x && Near(a.y, b.y), "rotation 90: scroll follows the fingers");
    const MacPoint c = MapClientToMac(1080, 1920, 1920, 1080, 270, 1920, 1080, 540, 900);
    const MacPoint d = MapClientToMac(1080, 1920, 1920, 1080, 270, 1920, 1080, 540, 1000);
    check(d.x < c.x && Near(c.y, d.y), "rotation 270: scroll follows the fingers");
  }
  {
    // Bars macOS puts inside a rotated frame (1470x956 pt MacBook Air in a 1920x1080 stream): the
    // frame's left bar is at the top of the screen at 90 deg, and touching it reaches nothing.
    const MacPoint bar = MapClientToMac(1080, 1920, 1920, 1080, 90, 1470, 956, 540, 20);
    check(bar.valid && !bar.inside && bar.x == 0, "rotation 90: macOS side bar is outside, clamped");
    const VideoRect mac = FitAspect(VideoRect{0, 0, 1920, 1080}, 1470, 956);
    // Mac top-left = frame (mac.left, 0) -> screen (1080 - 0, mac.left) at 90 deg.
    const MacPoint tl = MapClientToMac(1080, 1920, 1920, 1080, 90, 1470, 956, 1080, mac.left);
    check(tl.inside && Near(tl.x, 0) && Near(tl.y, 0), "rotation 90 with macOS bars: Mac top-left exact");
    const MacPoint br = MapClientToMac(1080, 1920, 1920, 1080, 90, 1470, 956, 0, mac.left + mac.width);
    check(br.inside && Near(br.x, 1) && Near(br.y, 1), "rotation 90 with macOS bars: Mac bottom-right exact");
  }
  check(!MapClientToMac(0, 0, 1920, 1080, 90, 0, 0, 1, 1).valid, "no window: invalid");
  check(!MapClientToMac(1080, 1920, 0, 0, 90, 0, 0, 1, 1).valid, "no frame: invalid");
  check(mar::protocol::AirPlayServer::IsMacModel("MacBookPro18,3") && mar::protocol::AirPlayServer::IsMacModel("Mac14,2") &&
            mar::protocol::AirPlayServer::IsMacModel("iMac21,1") && !mar::protocol::AirPlayServer::IsMacModel("iPhone14,2") &&
            !mar::protocol::AirPlayServer::IsMacModel("iPad13,1") && !mar::protocol::AirPlayServer::IsMacModel(""),
        "Mac models recognised (portrait fallback applies to Macs only)");
}

struct Recorder {
  std::vector<PointerState> v;
  GestureEngine g{[this](const PointerState& s) { v.push_back(s); }};
  Recorder() { g.SetPixelSize(1000, 1000); }
  PointerEvent Ev(std::uint32_t id, PointerEvent::Phase ph, double x, double y, std::int64_t t,
                  PointerEvent::Kind k = PointerEvent::Kind::Touch, bool contact = true, bool barrel = false) {
    PointerEvent e;
    e.id = id;
    e.phase = ph;
    e.x = x;
    e.y = y;
    e.t_ms = t;
    e.kind = k;
    e.in_contact = contact;
    e.barrel = barrel;
    return e;
  }
};

void TestGestures() {
  using Ph = PointerEvent::Phase;
  {  // tap = move, left down, left up (click 1)
    Recorder r;
    r.g.OnPointer(r.Ev(1, Ph::Down, 0.5, 0.5, 0));
    r.g.OnPointer(r.Ev(1, Ph::Update, 0.502, 0.5, 30));  // 2 px: within slop
    r.g.OnPointer(r.Ev(1, Ph::Up, 0.502, 0.5, 80));
    check(r.v.size() == 3, "tap emits 3 states");
    check(r.v.size() == 3 && r.v[0].buttons == 0 && r.v[0].pointer_valid, "tap: move first");
    check(r.v.size() == 3 && r.v[1].buttons == kLeftBit && r.v[1].click_count == 1 && r.v[1].x == 0.5f,
          "tap: left down at the touch point");
    check(r.v.size() == 3 && r.v[2].buttons == 0 && r.v[2].click_count == 1, "tap: release");
    check(!r.g.busy(), "tap: idle afterwards");
    // Second tap 200 ms later, 10 px away: double click.
    r.v.clear();
    r.g.OnPointer(r.Ev(2, Ph::Down, 0.51, 0.5, 280));
    r.g.OnPointer(r.Ev(2, Ph::Up, 0.51, 0.5, 330));
    check(r.v.size() == 3 && r.v[1].click_count == 2 && r.v[2].click_count == 2, "double tap -> click count 2");
    // Third tap too late: single click again.
    r.v.clear();
    r.g.OnPointer(r.Ev(3, Ph::Down, 0.51, 0.5, 900));
    r.g.OnPointer(r.Ev(3, Ph::Up, 0.51, 0.5, 950));
    check(r.v.size() == 3 && r.v[1].click_count == 1, "late tap -> click count 1");
  }
  {  // drag: beyond 8 px -> left down at the start point, then follow, then release
    Recorder r;
    r.g.OnPointer(r.Ev(1, Ph::Down, 0.2, 0.2, 0));
    r.g.OnPointer(r.Ev(1, Ph::Update, 0.205, 0.2, 20));  // 5 px
    check(r.v.size() == 1, "drag: nothing before slop");
    r.g.OnPointer(r.Ev(1, Ph::Update, 0.22, 0.2, 40));  // 20 px
    check(r.v.size() == 3 && r.v[1].buttons == kLeftBit && r.v[1].x == 0.2f && r.v[2].x == 0.22f,
          "drag: press at start, move to current");
    r.g.OnPointer(r.Ev(1, Ph::Update, 0.3, 0.25, 60));
    r.g.Tick(600);  // no long press once dragging, but keep-alive re-sends the held state
    const std::size_t n = r.v.size();
    check(n == 5 && r.v.back().buttons == kLeftBit && r.v.back().x == 0.3f, "drag: keep-alive while held");
    r.g.OnPointer(r.Ev(1, Ph::Up, 0.3, 0.25, 700));
    check(r.v.back().buttons == 0, "drag: release");
    r.g.Tick(2000);
    check(r.v.size() == n + 1, "no keep-alive when nothing is held");
  }
  {  // long press = right click, and the finger lift afterwards does nothing
    Recorder r;
    r.g.OnPointer(r.Ev(1, Ph::Down, 0.4, 0.4, 0));
    r.g.Tick(300);
    check(r.v.size() == 1, "long press: not yet");
    r.g.Tick(520);
    check(r.v.size() == 3 && r.v[1].buttons == kRightBit && r.v[2].buttons == 0, "long press -> right click");
    r.g.OnPointer(r.Ev(1, Ph::Up, 0.4, 0.4, 900));
    check(r.v.size() == 3 && !r.g.busy(), "long press: lift is silent");
  }
  {  // two fingers: scroll by the centroid movement, no click, no cursor jump
    Recorder r;
    r.g.OnPointer(r.Ev(1, Ph::Down, 0.4, 0.5, 0));
    r.g.OnPointer(r.Ev(2, Ph::Down, 0.6, 0.5, 20));
    r.g.OnPointer(r.Ev(1, Ph::Update, 0.4, 0.45, 40));
    r.g.OnPointer(r.Ev(2, Ph::Update, 0.6, 0.45, 41));
    check(r.v.size() == 3, "scroll: one state per finger update");
    float dy = 0;
    for (std::size_t i = 1; i < r.v.size(); ++i) {
      dy += r.v[i].scroll_dy;
      check(!r.v[i].pointer_valid && r.v[i].buttons == 0, "scroll: no move / no button");
    }
    check(std::abs(dy - (-0.05f)) < 1e-5f, "scroll: total dy = centroid movement");
    r.g.Tick(1000);  // no long press while scrolling
    r.g.OnPointer(r.Ev(1, Ph::Up, 0.4, 0.45, 1100));
    r.g.OnPointer(r.Ev(2, Ph::Update, 0.6, 0.40, 1120));  // one finger left: keeps scrolling smoothly
    r.g.OnPointer(r.Ev(2, Ph::Up, 0.6, 0.40, 1150));
    bool any_button = false;
    for (const auto& s : r.v) any_button |= s.buttons != 0;
    check(!any_button && !r.g.busy(), "scroll: never clicks, idle afterwards");
    check(std::abs(r.v.back().scroll_dy - (-0.05f)) < 1e-5f, "scroll: no jump when a finger lifts");
  }
  {  // pen: hover moves, tip presses left, barrel presses right, double tap counts
    Recorder r;
    const auto Pen = PointerEvent::Kind::Pen;
    r.g.OnPointer(r.Ev(9, Ph::Update, 0.1, 0.1, 0, Pen, false));
    check(r.v.size() == 1 && r.v[0].buttons == 0 && r.v[0].pointer_valid, "pen hover moves");
    r.g.OnPointer(r.Ev(9, Ph::Down, 0.1, 0.1, 10, Pen, true));
    check(r.v.back().buttons == kLeftBit && r.v.back().click_count == 1, "pen tip = left");
    r.g.OnPointer(r.Ev(9, Ph::Update, 0.15, 0.1, 20, Pen, true));
    check(r.v.back().buttons == kLeftBit && r.v.back().x == 0.15f, "pen drag");
    r.g.OnPointer(r.Ev(9, Ph::Up, 0.15, 0.1, 30, Pen, false));
    check(r.v.back().buttons == 0, "pen lift");
    r.g.OnPointer(r.Ev(9, Ph::Down, 0.105, 0.1, 150, Pen, true));
    check(r.v.back().click_count == 2, "pen double tap (near the first press)");
    r.g.OnPointer(r.Ev(9, Ph::Up, 0.105, 0.1, 170, Pen, false));
    r.g.OnPointer(r.Ev(9, Ph::Down, 0.5, 0.5, 1000, Pen, true, true));
    check(r.v.back().buttons == kRightBit && r.v.back().click_count == 1, "pen barrel = right");
    // A finger while the pen writes is ignored (palm).
    const std::size_t n = r.v.size();
    r.g.OnPointer(r.Ev(1, Ph::Down, 0.8, 0.8, 1010));
    check(r.v.size() == n, "palm ignored while the pen is down");
    r.g.Reset();
    check(r.v.back().buttons == 0 && !r.g.busy(), "reset releases the pen button");
  }
  {  // cancel during a drag releases the button
    Recorder r;
    r.g.OnPointer(r.Ev(1, Ph::Down, 0.2, 0.2, 0));
    r.g.OnPointer(r.Ev(1, Ph::Update, 0.3, 0.2, 10));
    r.g.OnPointer(r.Ev(1, Ph::Cancel, 0.3, 0.2, 20));
    check(r.v.back().buttons == 0 && !r.g.busy(), "cancel releases");
  }
}

void TestAddresses() {
  sockaddr_in6 a{};
  check(TouchSender::ResolveTarget("192.168.0.23", 47800, a), "IPv4 parsed");
  check(a.sin6_family == AF_INET6 && ntohs(a.sin6_port) == 47800 && a.sin6_addr.u.Byte[10] == 0xff &&
            a.sin6_addr.u.Byte[11] == 0xff && a.sin6_addr.u.Byte[12] == 192 && a.sin6_addr.u.Byte[15] == 23,
        "IPv4 mapped to ::ffff:");
  // UxPlay's link-local format: four groups after fe80:: and the interface index as zone.
  check(TouchSender::ResolveTarget("fe80::1c2b:3d4e:5f60:7a8b%15", 47800, a), "link-local with zone parsed");
  check(a.sin6_addr.u.Byte[0] == 0xfe && a.sin6_addr.u.Byte[1] == 0x80 && a.sin6_addr.u.Byte[8] == 0x1c &&
            a.sin6_addr.u.Byte[15] == 0x8b && a.sin6_scope_id == 15,
        "link-local address and scope id");
  check(TouchSender::ResolveTarget("2001:0db8:0000:0000:0000:0000:0000:0001", 47801, a), "full IPv6 parsed");
  check(a.sin6_addr.u.Byte[0] == 0x20 && a.sin6_addr.u.Byte[15] == 1 && ntohs(a.sin6_port) == 47801, "full IPv6 bytes");
  check(!TouchSender::ResolveTarget("", 47800, a), "empty rejected");
  check(!TouchSender::ResolveTarget("macbook.local", 47800, a), "host names rejected (numeric only)");

  using mar::protocol::AirPlayServer;
  check(AirPlayServer::IsAddressText("192.168.0.23"), "address: IPv4");
  check(AirPlayServer::IsAddressText("fe80::1c2b:3d4e:5f60:7a8b%15"), "address: link-local");
  check(AirPlayServer::IsAddressText("2001:0db8:0000:0000:0000:0000:0000:0001"), "address: full IPv6");
  check(!AirPlayServer::IsAddressText(""), "address: empty rejected");
  check(!AirPlayServer::IsAddressText("1.2.3.4; rm"), "address: junk rejected");

  // F-2: the target is the address of the connection that sent the SETUP. Another TCP peer that
  // connected in between (it used to overwrite a shared "last Remote:" value) does not matter.
  AirPlayServer server;
  check(server.AdmitClient("AA:BB:CC:DD:EE:FF", "MacBookPro18,3", "192.168.0.23") &&
            server.client_ip() == "192.168.0.23",
        "admitted sender's own address");
  check(server.AdmitClient("AA:BB:CC:DD:EE:FF", "MacBookPro18,3", "192.168.0.23") &&
            server.client_ip() == "192.168.0.23",
        "second SETUP of the same connection keeps it");
  server.SetBlockNewConnections(true);
  check(!server.AdmitClient("11:22:33:44:55:66", "iPhone14,2", "192.168.0.66") &&
            server.client_ip() == "192.168.0.23",
        "blocked newcomer does not move the target");
  server.SetBlockNewConnections(false);
  check(server.AdmitClient("AA:BB:CC:DD:EE:FF", "MacBookPro18,3", "bad; addr") && server.client_ip().empty(),
        "invalid address text: no target");
  server.ForgetClient();
  check(server.client_ip().empty(), "forgotten");
}

// Fake mac-touch-agent: answers Pings with Pongs, ListRequests with a display list, and records
// State packets. target_aware = an agent with display selection (kTargetEcho, list, chosen ID).
struct FakeAgent {
  SOCKET s = INVALID_SOCKET;
  std::uint16_t port = 0;
  Key key;
  bool target_aware = false;
  bool keep_serving = false;  // false: stop at the first State
  std::atomic<bool> stop{false};
  std::atomic<int> list_requests{0};

  std::mutex mu;  // guards everything below (Serve runs on its own thread)
  bool got_ping = false, got_state = false;
  bool paused = false;          // answer Pongs with kAgentPaused (menu bar app paused)
  float last_ping_rtt = -1.0f;  // RTT the receiver put in its last Ping
  int pings = 0;                // Pings received, and the nonce (session, seq) of the last one
  std::uint64_t last_ping_session = 0;
  std::uint32_t last_ping_seq = 0;
  Packet state;
  std::uint32_t version = 1;
  std::vector<MacDisplay> displays;
  std::uint32_t out_seq = 0;  // the agent's own send counter (GCM nonce of Pongs and lists)

  FakeAgent(int family, const char* code) : key(DeriveKey(code)) {
    s = socket(family, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_storage ss{};
    int len;
    if (family == AF_INET) {
      auto* a = reinterpret_cast<sockaddr_in*>(&ss);
      a->sin_family = AF_INET;
      a->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
      len = sizeof(sockaddr_in);
    } else {
      auto* a = reinterpret_cast<sockaddr_in6*>(&ss);
      a->sin6_family = AF_INET6;
      a->sin6_addr = in6addr_loopback;
      len = sizeof(sockaddr_in6);
    }
    bind(s, reinterpret_cast<sockaddr*>(&ss), len);
    getsockname(s, reinterpret_cast<sockaddr*>(&ss), &len);
    port = ntohs(family == AF_INET ? reinterpret_cast<sockaddr_in*>(&ss)->sin_port
                                   : reinterpret_cast<sockaddr_in6*>(&ss)->sin6_port);
  }
  ~FakeAgent() { closesocket(s); }

  void SetDisplays(std::vector<MacDisplay> d) {
    std::lock_guard lock(mu);
    displays = std::move(d);
    ++version;
  }

  // Like the real agent: the requested display if connected, else an extended display (an
  // "AirPlay" one first), else the built-in screen.
  const MacDisplay* Choose(std::uint32_t target) const {
    for (const auto& d : displays)
      if (d.id == target) return &d;
    for (const auto& d : displays)
      if (!d.builtin && d.name.find("AirPlay") != std::string::npos) return &d;
    for (const auto& d : displays)
      if (!d.builtin) return &d;
    return displays.empty() ? nullptr : &displays.front();
  }

  void Serve(int timeout_ms) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    std::uint8_t buf[128];
    while (std::chrono::steady_clock::now() < end && !stop) {
      {
        std::lock_guard lock(mu);
        if (got_state && !keep_serving) break;
      }
      fd_set rd;
      FD_ZERO(&rd);
      FD_SET(s, &rd);
      timeval tv{0, 50000};
      if (select(0, &rd, nullptr, nullptr, &tv) <= 0) continue;
      sockaddr_storage from{};
      int fl = sizeof(from);
      const int n = recvfrom(s, reinterpret_cast<char*>(buf), sizeof(buf), 0, reinterpret_cast<sockaddr*>(&from), &fl);
      Packet p;
      if (n <= 0 || !Decode(buf, static_cast<std::size_t>(n), key, p)) continue;
      std::lock_guard lock(mu);
      if (p.type == PacketType::Ping) {
        got_ping = true;
        ++pings;
        last_ping_session = p.session;
        last_ping_seq = p.seq;
        last_ping_rtt = p.ping_rtt_ms();
        Packet r;
        r.type = PacketType::Pong;
        r.session = p.session;
        r.seq = p.seq;
        r.agent_nonce = 0xA5A5A5A5DEADBEEFULL;
        r.display_w = 1470;  // an old agent: always its own (built-in) screen
        r.display_h = 956;
        if (target_aware) {
          const MacDisplay* d = Choose(p.target_display());
          r.display_w = static_cast<std::uint16_t>(d ? d->w : 0);
          r.display_h = static_cast<std::uint16_t>(d ? d->h : 0);
          r.flags = kTargetEcho;
          r.set_list_version(version);
          r.set_chosen_display(d ? d->id : 0);
        }
        if (paused) r.flags |= kAgentPaused;
        r.wire_seq = ++out_seq;
        const Wire w = Encode(r, key).value();
        sendto(s, reinterpret_cast<const char*>(w.data()), static_cast<int>(w.size()), 0,
               reinterpret_cast<sockaddr*>(&from), fl);
      } else if (p.type == PacketType::ListRequest && target_aware && p.agent_nonce == 0xA5A5A5A5DEADBEEFULL) {
        ++list_requests;
        DisplayList l;
        l.session = p.session;
        l.agent_nonce = p.agent_nonce;
        l.version = version;
        l.displays = displays;
        l.wire_seq = ++out_seq;
        const auto w = EncodeDisplayList(l, key);
        sendto(s, reinterpret_cast<const char*>(w.data()), static_cast<int>(w.size()), 0,
               reinterpret_cast<sockaddr*>(&from), fl);
      } else if (p.type == PacketType::State && p.agent_nonce == 0xA5A5A5A5DEADBEEFULL) {
        got_state = true;
        state = p;
      }
    }
  }
};

void TestLoopback(int family, const char* target, const char* label) {
  const char* code = "WXYZ-2345-6789";
  FakeAgent agent(family, code);
  TouchSender sender;
  check(sender.Start(), "sender socket");
  check(sender.status().state == TouchSender::State::Off, "off before configure");
  sender.Configure(true, agent.port, "");
  sender.SetTarget(target);
  check(sender.status().state == TouchSender::State::NoCode, "no code -> NoCode");
  sender.Configure(true, agent.port, code);
  std::thread serve([&] { agent.Serve(4000); });
  bool connected = false;
  for (int i = 0; i < 300 && !connected; ++i) {
    connected = sender.status().state == TouchSender::State::Connected;
    if (!connected) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  char what[128];
  std::snprintf(what, sizeof(what), "%s: Ping/Pong -> Connected", label);
  check(connected, what);
  const auto st = sender.status();
  std::snprintf(what, sizeof(what), "%s: agent display size reported", label);
  check(st.display_w == 1470 && st.display_h == 956, what);
  PointerState ps;
  ps.x = 0.5f;
  ps.y = 0.25f;
  ps.pointer_valid = true;
  ps.buttons = kLeftBit;
  ps.click_count = 1;
  sender.SendState(ps);
  serve.join();
  std::snprintf(what, sizeof(what), "%s: State with agent nonce received", label);
  check(agent.got_state && agent.state.x == 0.5f && agent.state.y == 0.25f && agent.state.buttons == kLeft &&
            agent.state.flags == kPointerValid,
        what);
  std::printf("%s loopback: ping=%d state=%d rtt=%.1f ms\n", label, agent.got_ping, agent.got_state, st.rtt_ms);
  sender.SetTarget("");
  check(sender.status().state == TouchSender::State::NoSession, "no sender address -> NoSession");
  sender.Stop();
}

void TestWrongCodeNeverConnects() {
  FakeAgent agent(AF_INET, "AAAA-BBBB-CCCC");
  TouchSender sender;
  sender.Start();
  sender.Configure(true, agent.port, "AAAA-BBBB-CCCD");
  sender.SetTarget("127.0.0.1");
  std::thread serve([&] { agent.Serve(1500); });
  serve.join();
  check(!agent.got_ping && sender.status().state == TouchSender::State::Waiting, "wrong code: agent ignores, Waiting");
  sender.Stop();
}

// Audit D-1: the session id is half of the GCM nonce. Without a random one nothing may be sent (a
// constant fallback would repeat nonces under the same key on every launch), and the counter wrap
// must not keep or reuse the session.
std::optional<std::uint64_t> FailingRandom() { return std::nullopt; }
std::atomic<int> g_once_calls{0};
std::optional<std::uint64_t> OnceRandom() {  // works for the first session only
  if (g_once_calls++ == 0) return 0x1111222233334444ULL;
  return std::nullopt;
}
std::optional<std::uint64_t> StuckRandom() { return 0x5555666677778888ULL; }  // always the same value

void TestRandomFailure() {
  const char* code = "WXYZ-2345-6789";
  {
    FakeAgent agent(AF_INET, code);
    TouchSender sender(FailingRandom);
    sender.Start();
    sender.Configure(true, agent.port, code);
    sender.SetTarget("127.0.0.1");
    std::thread serve([&] { agent.Serve(1500); });
    serve.join();
    check(!agent.got_ping && sender.status().state == TouchSender::State::Waiting,
          "no random session: nothing sent, Waiting");
    sender.Stop();
  }
  struct Case {
    TouchSender::RandomSource random;
    std::uint64_t session;
    const char* label;
  };
  for (const Case& c : {Case{OnceRandom, 0x1111222233334444ULL, "generator fails at the wrap"},
                        Case{StuckRandom, 0x5555666677778888ULL, "generator repeats at the wrap"}}) {
    g_once_calls = 0;
    FakeAgent agent(AF_INET, code);
    TouchSender sender(c.random, 0xFFFFFFFEu);  // the next packet uses the last seq of the session
    sender.Start();
    sender.Configure(true, agent.port, code);
    sender.SetTarget("127.0.0.1");
    std::thread serve([&] { agent.Serve(2600); });  // covers the Pings at 0, 1 and 2 s
    serve.join();
    sender.Stop();
    char what[128];
    std::snprintf(what, sizeof(what), "%s: only the Ping with seq 0xFFFFFFFF, then nothing", c.label);
    std::lock_guard lock(agent.mu);
    check(agent.pings == 1 && agent.last_ping_session == c.session && agent.last_ping_seq == 0xFFFFFFFFu, what);
  }
}

MacDisplay Disp(std::uint32_t id, const char* name, int w, int h, bool builtin = false) {
  MacDisplay d;
  d.id = id;
  d.name = name;
  d.w = w;
  d.h = h;
  d.pw = w * 2;
  d.ph = h * 2;
  d.builtin = builtin;
  d.main = builtin;
  return d;
}

// Display list message: round trip, tamper / size / magic checks, and the automatic choice.
void TestDisplayList() {
  const Key key = GoldenKey();
  DisplayList l;
  l.session = 0x1122334455667788ULL;
  l.agent_nonce = 0x99AABBCCDDEEFF00ULL;
  l.version = 42;
  l.wire_seq = 5;
  l.displays = {Disp(1, "Built-in Retina Display", 1470, 956, true), Disp(0x4280A1C3, "LG HDR 4K", 2560, 1440),
                Disp(3, "SPACE AirPlay", 1920, 1080)};
  l.displays[2].mirrors = 0;
  l.displays[1].name = "LG HDR 4K \"Ü\"";  // JSON escaping and UTF-8
  const auto w = EncodeDisplayList(l, key);
  check(w.size() > 50 && w.size() <= kMaxDisplayListSize && std::memcmp(w.data(), "MTL2", 4) == 0, "list: framing");
  check(Hex(w.data(), w.size()).find("4c472048445220344b") == std::string::npos, "list: JSON encrypted");
  DisplayList back;
  check(DecodeDisplayList(w.data(), w.size(), key, back), "list: decodes");
  check(back.session == l.session && back.agent_nonce == l.agent_nonce && back.version == 42 && back.wire_seq == 5 &&
            back.displays == l.displays,
        "list: round trip");
  auto bad = w;
  bad[30] ^= 1;
  check(!DecodeDisplayList(bad.data(), bad.size(), key, back), "list: tampered JSON rejected");
  bad = w;
  bad[bad.size() - 1] ^= 1;
  check(!DecodeDisplayList(bad.data(), bad.size(), key, back), "list: tampered tag rejected");
  bad = w;
  bad[16] ^= 1;
  check(!DecodeDisplayList(bad.data(), bad.size(), key, back), "list: tampered header rejected");
  check(!DecodeDisplayList(w.data(), w.size() - 1, key, back), "list: truncated rejected");
  check(!DecodeDisplayList(w.data(), w.size(), DeriveKey("ABCD-EFGH-JKMP"), back), "list: other key rejected");
  bad = w;
  bad[3] = '1';
  check(!DecodeDisplayList(bad.data(), bad.size(), key, back), "list: magic checked");

  check(AutoDisplay(l.displays, "SPACE AirPlay") == 3, "auto: receiver name, exact");
  check(AutoDisplay(l.displays, "space airplay") == 3, "auto: case-insensitive");
  check(AutoDisplay(l.displays, "Other Receiver") == 3, "auto: any AirPlay display, not HDMI");
  const std::vector<MacDisplay> no_airplay = {l.displays[0], l.displays[1]};
  check(AutoDisplay(no_airplay, "SPACE AirPlay") == 0, "auto: no AirPlay display -> agent decides");
  check(AutoDisplay({}, "SPACE AirPlay") == 0, "auto: empty list");

  Packet p;
  p.type = PacketType::Pong;
  p.set_list_version(0xDEADBEEF);
  p.set_chosen_display(0x4280A1C3);
  p.display_w = 2560;
  p.display_h = 1440;
  Packet q;
  check(Decode(Encode(p, key).value().data(), kPacketSize, key, q) && q.list_version() == 0xDEADBEEF &&
            q.chosen_display() == 0x4280A1C3 && q.display_w == 2560,
        "Pong: list version and chosen display survive the wire");
  Packet r;
  r.type = PacketType::ListRequest;
  r.set_target_display(0x4280A1C3);
  check(Decode(Encode(r, key).value().data(), kPacketSize, key, q) && q.type == PacketType::ListRequest &&
            q.target_display() == 0x4280A1C3,
        "ListRequest: decodes with its target");

  // Golden list shared with the Swift tests (TouchCoreTests.goldenList): same key as the golden
  // packet. Both sides write compact JSON with sorted keys, so the bytes must match exactly.
  DisplayList g;
  g.session = 0x1122334455667788ULL;
  g.agent_nonce = 0x99AABBCCDDEEFF00ULL;
  g.version = 7;
  g.wire_seq = 9;
  g.displays = {Disp(1, "Built-in Retina Display", 1470, 956, true), Disp(0x4280A1C3, "SPACE AirPlay", 1920, 1080)};
  g.displays[1].pw = 1920;
  g.displays[1].ph = 1080;
  g.displays[1].mirrors = 0;
  const auto gw = EncodeDisplayList(g, key);
  const std::string glist = Hex(gw.data(), gw.size());
  std::printf("golden list %s\n", glist.c_str());
  check(glist == GOLDEN_LIST, "golden display list (same bytes as the Swift agent)");
}

// F1 > 터치 / 펜 > 터치 대상 with built-in + HDMI + AirPlay displays: automatic picks the display
// named like the receiver, a specific display can be chosen, a vanished display falls back to
// automatic, and the same screen under a new ID is found again by name.
void TestTargetSelection() {
  const char* code = "ABCD-EFGH-JKMN";
  FakeAgent agent(AF_INET, code);
  agent.target_aware = true;
  agent.keep_serving = true;
  agent.displays = {Disp(1, "Built-in Retina Display", 1470, 956, true), Disp(2, "LG HDR 4K", 2560, 1440),
                    Disp(3, "Test AirPlay", 1920, 1080)};
  TouchSender sender;
  sender.Start();
  sender.Configure(true, agent.port, code, {0, "", "Test AirPlay"});
  sender.SetTarget("127.0.0.1");
  std::thread serve([&] { agent.Serve(20000); });
  const auto wait_for = [&](std::uint32_t id, int w, int h, int ms = 3000) {
    for (int i = 0; i < ms / 10; ++i) {
      const auto st = sender.status();
      if (st.state == TouchSender::State::Connected && st.effective_display == id && st.chosen_display == id &&
          st.display_w == w && st.display_h == h)
        return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
  };
  check(wait_for(3, 1920, 1080), "auto: the display named like the receiver (not HDMI)");
  auto st = sender.status();
  check(st.target_supported && st.displays.size() == 3 && st.list_version == 1 && !st.selection_missing,
        "auto: list received");

  sender.Configure(true, agent.port, code, {2, "LG HDR 4K", "Test AirPlay"});
  check(wait_for(2, 2560, 1440, 1000), "HDMI chosen: size follows within one Ping");
  PointerState ps;
  ps.x = 0.25f;
  ps.y = 0.75f;
  ps.pointer_valid = true;
  sender.SendState(ps);
  bool got = false;
  for (int i = 0; i < 100 && !got; ++i) {
    {
      std::lock_guard lock(agent.mu);
      got = agent.got_state && agent.state.target_display() == 2 && agent.state.flags == kPointerValid;
    }
    if (!got) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  check(got, "HDMI chosen: State carries display 2");

  // HDMI unplugged: the list version changes, the selection is missing, automatic takes over.
  agent.SetDisplays({Disp(1, "Built-in Retina Display", 1470, 956, true), Disp(3, "Test AirPlay", 1920, 1080)});
  bool fell_back = false;
  for (int i = 0; i < 400 && !fell_back; ++i) {
    st = sender.status();
    fell_back = st.selection_missing && st.effective_display == 3 && st.display_w == 1920 && st.displays.size() == 2;
    if (!fell_back) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  check(fell_back, "HDMI gone: safe fallback to automatic (AirPlay display)");

  // Plugged in again with a new ID: found again by name.
  agent.SetDisplays({Disp(1, "Built-in Retina Display", 1470, 956, true), Disp(7, "LG HDR 4K", 2560, 1440),
                     Disp(3, "Test AirPlay", 1920, 1080)});
  check(wait_for(7, 2560, 1440, 4000) && !sender.status().selection_missing, "HDMI back with a new ID: same screen");

  sender.Configure(true, agent.port, code, {1, "Built-in Retina Display", "Test AirPlay"});
  check(wait_for(1, 1470, 956, 1000), "built-in chosen");
  check(agent.list_requests >= 3, "list requested on each version change");
  agent.stop = true;
  serve.join();
  sender.Stop();

  // An agent without target selection: its size is used whatever the selection, marked unsupported.
  FakeAgent old(AF_INET, code);
  TouchSender s2;
  s2.Start();
  s2.Configure(true, old.port, code, {2, "LG HDR 4K", ""});
  s2.SetTarget("127.0.0.1");
  std::thread serve2([&] { old.Serve(1500); });
  bool ok = false;
  for (int i = 0; i < 150 && !ok; ++i) {
    const auto s = s2.status();
    ok = s.state == TouchSender::State::Connected && s.display_w == 1470 && !s.target_supported;
    if (!ok) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  check(ok, "old agent: connected, target selection reported unsupported");
  check(old.list_requests == 0, "old agent: no list requests");
  serve2.join();
  s2.Stop();
}

// 1.2: the receiver's RTT rides in Ping bytes 28..31 (Mac menu bar shows it) and the Pong flag
// kAgentPaused reports a pause made in the menu bar app. Golden bytes shared with the Swift tests.
void TestRttAndPause() {
  const Key key = GoldenKey();
  Packet ping;
  ping.type = PacketType::Ping;
  ping.session = 0x1122334455667788ULL;
  ping.seq = 7;
  ping.set_target_display(0);
  ping.set_ping_rtt_ms(3.5f);
  const Wire wp = Encode(ping, key).value();
  Packet q;
  check(Decode(wp.data(), wp.size(), key, q) && q.ping_rtt_ms() == 3.5f, "Ping RTT round trip");
  std::printf("golden ping-rtt %s\n", Hex(wp.data(), wp.size()).c_str());

  Packet pong;
  pong.type = PacketType::Pong;
  pong.flags = kTargetEcho | kAgentPaused;
  pong.wire_seq = 1;
  check(Decode(Encode(pong, key).value().data(), kPacketSize, key, q) && q.flags == 0x0C,
        "Pong flags: echo + paused = 0x0C");

  const char* code = "WXYZ-2345-6789";
  FakeAgent agent(AF_INET, code);
  agent.target_aware = true;
  agent.keep_serving = true;
  agent.SetDisplays({{1, "Built-in Retina Display", 1470, 956, 2940, 1912, true, true, 0}});
  TouchSender sender;
  check(sender.Start(), "sender socket (rtt/pause)");
  sender.Configure(true, agent.port, code);
  sender.SetTarget("127.0.0.1");
  std::thread serve([&] { agent.Serve(6000); });
  auto wait = [&](auto pred, int ms) {
    for (int i = 0; i < ms / 10; ++i) {
      if (pred()) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return pred();
  };
  check(wait([&] { return sender.status().state == TouchSender::State::Connected; }, 2000), "rtt/pause: connected");
  check(wait([&] { std::lock_guard l(agent.mu); return agent.last_ping_rtt > 0.0f; }, 2500),
        "rtt/pause: a later Ping carries the measured RTT");
  check(!sender.status().agent_paused, "not paused at first");
  {
    std::lock_guard l(agent.mu);
    agent.paused = true;
  }
  check(wait([&] { return sender.status().agent_paused; }, 2500), "pause reported via Pong flag");
  {
    std::lock_guard l(agent.mu);
    agent.paused = false;
  }
  check(wait([&] { return !sender.status().agent_paused; }, 2500), "resume reported");
  agent.stop = true;
  serve.join();
  sender.Stop();
}

}  // namespace

int main() {
  WSADATA wsa{};
  WSAStartup(MAKEWORD(2, 2), &wsa);
  TestCrypto();
  TestPacket();
  TestGeometry();
  TestRotation();
  TestGestures();
  TestAddresses();
  TestLoopback(AF_INET, "127.0.0.1", "IPv4");
  TestLoopback(AF_INET6, "::1", "IPv6");
  TestWrongCodeNeverConnects();
  TestRandomFailure();
  TestDisplayList();
  TestTargetSelection();
  TestRttAndPause();
  WSACleanup();
  if (failures) {
    std::fprintf(stderr, "%d failure(s)\n", failures);
    return 1;
  }
  std::printf("touch_test: all checks passed\n");
  return 0;
}
