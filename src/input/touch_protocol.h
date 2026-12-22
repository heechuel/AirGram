#pragma once
#include <array>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Wire format shared with mac-touch-agent: protocol MTA2 (docs/security-hardening-design.md 2).
//
// Every packet is AES-256-GCM: a 20-byte clear header (authenticated as AAD), the encrypted body and
// a 16-byte tag. The 12-byte GCM nonce is header bytes 8..19 (id || seq), and each direction has its
// own key, so a nonce is never used twice under one key:
//
//   0 magic "MTA2"   4 type   5 direction (1 = Windows -> Mac, 2 = Mac -> Windows)   6 reserved (2) = 0
//   8 id (u64)       16 seq (u32)
//
//   Windows -> Mac (State, Ping, ListRequest, Key): id = session, seq = the sender's packet counter.
//   Mac -> Windows (Pong): id = agent nonce, seq = the agent's own send counter (`wire_seq`); the
//   Ping's session and seq it answers travel inside the encrypted body.
//
// Body (44 bytes, little-endian, the 1.x field layout without the magic):
//   0 type  1 buttons  2 click count  3 flags  4 session (u64)  12 agent nonce (u64)  20 seq (u32)
//   24 x (f32)  28 y (f32)  32 scroll dx (f32)  36 scroll dy (f32)  40 display w (u16)  42 display h (u16)
namespace mar::input {

constexpr std::size_t kHeaderSize = 20;
constexpr std::size_t kBodySize = 44;
constexpr std::size_t kTagSize = 16;
constexpr std::size_t kPacketSize = kHeaderSize + kBodySize + kTagSize;  // 80
constexpr std::uint16_t kDefaultTouchPort = 47800;
constexpr std::uint8_t kDirToMac = 1;
constexpr std::uint8_t kDirToWindows = 2;
constexpr std::uint32_t kPbkdf2Iterations = 600000;

// ListRequest (Windows -> Mac): asks for the display list; the answer is a DisplayList message.
// Key (1.4, docs/mvp6-keyboard-design.md section 3): one keyboard event plus every key held now.
enum class PacketType : std::uint8_t { State = 1, Ping = 2, Pong = 3, ListRequest = 4, Key = 5 };

// Key packet, byte 6 (click_count): what the packet carries besides the held-key bitmap.
enum KeyFlags : std::uint8_t {
  kKeyEvent = 1,        // byte 5 is a key that went down or up
  kKeyDown = 2,         // ... down (else up)
  kKeyRepeat = 4,       // ... auto-repeat of a held key
  kKeyReleaseAll = 8,   // everything released (focus lost, forwarding off, ...); the bitmap is empty
  kKeyInputSource = 16  // switch the Mac input source (한/영 "Mac에서 직접 전환")
};
using KeyBitmap = std::array<std::uint8_t, 16>;  // bit j of byte i = kVK 8*i+j held

enum Buttons : std::uint8_t { kLeft = 1, kRight = 2 };
// kTargetBuiltin (State and Ping, older receivers): with target display 0, use the MacBook
// built-in screen instead of the AirPlay display.
// kTargetEcho (Pong): the agent understands target selection; the Pong describes the display it
// chose for that Ping (size, id) and carries the agent's display list version.
// kAgentPaused (Pong, 1.2): touch / pen control is paused in the Mac menu bar app; State packets
// are ignored until it is resumed.
// kKeyboardCapable (Pong, 1.4): the agent injects Key packets.
enum Flags : std::uint8_t {
  kPointerValid = 1, kTargetBuiltin = 2, kTargetEcho = 4, kAgentPaused = 8, kKeyboardCapable = 16
};

struct Packet {
  PacketType type = PacketType::State;
  std::uint8_t buttons = 0;
  std::uint8_t click_count = 0;
  std::uint8_t flags = 0;
  std::uint64_t session = 0;
  std::uint64_t agent_nonce = 0;
  std::uint32_t seq = 0;
  float x = 0, y = 0;
  float scroll_dx = 0, scroll_dy = 0;
  std::uint16_t display_w = 0, display_h = 0;  // Pong: size of the chosen display (points)
  // Pong only: header seq, the agent's own send counter (part of the GCM nonce). Windows -> Mac
  // packets put `seq` in the header.
  std::uint32_t wire_seq = 0;

  // State / Ping / ListRequest: body bytes 40..43 are the target CGDirectDisplayID (0 = automatic).
  std::uint32_t target_display() const { return display_w | (static_cast<std::uint32_t>(display_h) << 16); }
  void set_target_display(std::uint32_t id) {
    display_w = static_cast<std::uint16_t>(id);
    display_h = static_cast<std::uint16_t>(id >> 16);
  }
  // Pong: x carries the display list version, y the CGDirectDisplayID it chose (bit patterns).
  std::uint32_t list_version() const { return Bits(x); }
  std::uint32_t chosen_display() const { return Bits(y); }
  void set_list_version(std::uint32_t v) { x = Float(v); }
  void set_chosen_display(std::uint32_t id) { y = Float(id); }
  // Ping (1.2): x carries the receiver's last measured round trip in ms (f32, 0 = none).
  float ping_rtt_ms() const { return x; }
  void set_ping_rtt_ms(float ms) { x = ms; }
  // Key: buttons = the event kVK, click_count = KeyFlags, x..scroll_dy = the held-key bitmap (bit
  // patterns; copied, never computed with, so any pattern survives).
  std::uint8_t key_code() const { return buttons; }
  std::uint8_t key_flags() const { return click_count; }
  KeyBitmap key_bitmap() const {
    KeyBitmap b{};
    const float f[4] = {x, y, scroll_dx, scroll_dy};
    for (int i = 0; i < 4; ++i) {
      const std::uint32_t u = Bits(f[i]);
      for (int j = 0; j < 4; ++j) b[i * 4 + j] = static_cast<std::uint8_t>(u >> (8 * j));
    }
    return b;
  }
  void set_key_bitmap(const KeyBitmap& b) {
    float* f[4] = {&x, &y, &scroll_dx, &scroll_dy};
    for (int i = 0; i < 4; ++i) {
      std::uint32_t u = 0;
      for (int j = 0; j < 4; ++j) u |= static_cast<std::uint32_t>(b[i * 4 + j]) << (8 * j);
      *f[i] = Float(u);
    }
  }

 private:
  static std::uint32_t Bits(float f) {
    std::uint32_t u;
    std::memcpy(&u, &f, 4);
    return u;
  }
  static float Float(std::uint32_t u) {
    float f;
    std::memcpy(&f, &u, 4);
    return f;
  }
};

using KeyBytes = std::array<std::uint8_t, 32>;
// The two AES-256 keys of one pairing code. `valid` is false for an empty code or a failed
// derivation: nothing is encoded or accepted with an invalid key.
struct Key {
  KeyBytes to_mac{};      // Windows -> Mac
  KeyBytes to_windows{};  // Mac -> Windows
  bool valid = false;
  bool operator==(const Key&) const = default;
};
using Wire = std::array<std::uint8_t, kPacketSize>;

// "abcd-efgh jklm" -> "ABCDEFGHJKLM".
std::string NormalizePairingCode(std::string_view code);
// K = PBKDF2-HMAC-SHA256(normalized code, "mar-touch-v2/pbkdf2", iterations, 32 bytes), then
// KeyFromMaster(K). A few hundred ms at the default count; the last results are cached. An empty
// code gives an invalid key.
Key DeriveKey(std::string_view pairing_code, std::uint32_t iterations = kPbkdf2Iterations);
// to_mac = HMAC-SHA256(K, "mar-touch-v2 windows->mac"), to_windows = HMAC-SHA256(K, "mar-touch-v2 mac->windows").
Key KeyFromMaster(const KeyBytes& master);

// Direction and header follow the type (Pong: Mac -> Windows, else Windows -> Mac). nullopt for an
// invalid key, an unknown type or a BCrypt failure: the caller sends nothing.
std::optional<Wire> Encode(const Packet& p, const Key& key);
// Checks size, magic, the direction of the type, the GCM tag (header as AAD) and that the body agrees
// with the header. false for anything else; `out` is written only on success.
bool Decode(const std::uint8_t* data, std::size_t size, const Key& key, Packet& out);

// ---- Display list (Mac -> Windows, answer to ListRequest) ------------------------------------
//   header: 0 "MTL2"  4 type 0  5 direction 2  6 reserved (2)  8 agent nonce (u64)  16 agent send seq (u32)
//   encrypted body: 0 session (u64, of the request)  8 list version (u32)  12 JSON length (u16)  14 JSON
//   then the 16-byte GCM tag (key: to_windows, nonce: header bytes 8..19, AAD: the header).
// JSON: {"displays":[{"id":1,"name":"…","w":1470,"h":956,"pw":2940,"ph":1912,
//                     "builtin":true,"main":true,"mirrors":0}, …]}
struct MacDisplay {
  std::uint32_t id = 0;
  std::string name;
  int w = 0, h = 0;    // points (CGDisplayBounds)
  int pw = 0, ph = 0;  // pixels of the current mode
  bool builtin = false, main = false;
  std::uint32_t mirrors = 0;  // display this one mirrors, 0 = none
  bool operator==(const MacDisplay&) const = default;
};
struct DisplayList {
  std::uint64_t session = 0;
  std::uint64_t agent_nonce = 0;
  std::uint32_t version = 0;
  std::uint32_t wire_seq = 0;  // the agent's send counter (header seq)
  std::vector<MacDisplay> displays;
};
constexpr std::size_t kMaxDisplayListSize = 1400;
constexpr std::size_t kListBodyHeader = 14;

// Tests / reference. Empty for an invalid key or a BCrypt failure.
std::vector<std::uint8_t> EncodeDisplayList(const DisplayList& l, const Key& key);
bool DecodeDisplayList(const std::uint8_t* data, std::size_t size, const Key& key, DisplayList& out);

// Which display "자동 (AirPlay 화면 우선)" means: the one named like this receiver (macOS names the
// AirPlay display after it), else one whose name contains "AirPlay"; 0 if none (the agent then
// picks: extended display, else the built-in screen).
std::uint32_t AutoDisplay(const std::vector<MacDisplay>& displays, std::string_view receiver_name);

// Exposed for tests (RFC 4231, FIPS 180-2, PBKDF2 and GCM vectors). nullopt / false on a BCrypt
// failure, never a value that could pass for a result.
std::optional<KeyBytes> HmacSha256(const std::uint8_t* key, std::size_t key_len, const std::uint8_t* msg,
                                   std::size_t msg_len);
std::optional<KeyBytes> Sha256(const std::uint8_t* msg, std::size_t len);
std::optional<KeyBytes> Pbkdf2Sha256(std::string_view password, std::string_view salt, std::uint32_t iterations);
// AES-256-GCM with a 12-byte nonce and a 16-byte tag. `out` receives ciphertext || tag
// (plain_len + 16 bytes).
bool AesGcmSeal(const KeyBytes& key, const std::uint8_t* nonce12, const std::uint8_t* aad, std::size_t aad_len,
                const std::uint8_t* plain, std::size_t plain_len, std::uint8_t* out);
// `in` is ciphertext || tag (in_len >= 16); `plain` receives in_len - 16 bytes. false if the tag
// does not verify (then `plain` is zeroed).
bool AesGcmOpen(const KeyBytes& key, const std::uint8_t* nonce12, const std::uint8_t* aad, std::size_t aad_len,
                const std::uint8_t* in, std::size_t in_len, std::uint8_t* plain);

}  // namespace mar::input
