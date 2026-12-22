#include "input/touch_protocol.h"

#include <windows.h>
#include <bcrypt.h>

#include <cctype>
#include <cstring>
#include <deque>
#include <mutex>
#include <utility>

#include <nlohmann/json.hpp>

namespace mar::input {
namespace {

constexpr char kMagic[4] = {'M', 'T', 'A', '2'};
constexpr char kListMagic[4] = {'M', 'T', 'L', '2'};
constexpr char kSalt[] = "mar-touch-v2/pbkdf2";
constexpr char kLabelToMac[] = "mar-touch-v2 windows->mac";
constexpr char kLabelToWindows[] = "mar-touch-v2 mac->windows";

void Put16(std::uint8_t* p, std::uint16_t v) {
  p[0] = static_cast<std::uint8_t>(v);
  p[1] = static_cast<std::uint8_t>(v >> 8);
}
void Put32(std::uint8_t* p, std::uint32_t v) {
  for (int i = 0; i < 4; ++i) p[i] = static_cast<std::uint8_t>(v >> (8 * i));
}
void Put64(std::uint8_t* p, std::uint64_t v) {
  for (int i = 0; i < 8; ++i) p[i] = static_cast<std::uint8_t>(v >> (8 * i));
}
void PutF(std::uint8_t* p, float f) {
  std::uint32_t u;
  std::memcpy(&u, &f, 4);
  Put32(p, u);
}
std::uint16_t Get16(const std::uint8_t* p) { return static_cast<std::uint16_t>(p[0] | (p[1] << 8)); }
std::uint32_t Get32(const std::uint8_t* p) {
  std::uint32_t v = 0;
  for (int i = 3; i >= 0; --i) v = (v << 8) | p[i];
  return v;
}
std::uint64_t Get64(const std::uint8_t* p) {
  std::uint64_t v = 0;
  for (int i = 7; i >= 0; --i) v = (v << 8) | p[i];
  return v;
}
float GetF(const std::uint8_t* p) {
  const std::uint32_t u = Get32(p);
  float f;
  std::memcpy(&f, &u, 4);
  return f;
}

std::optional<KeyBytes> BcryptHash(const std::uint8_t* key, std::size_t key_len, const std::uint8_t* msg,
                                   std::size_t msg_len, bool hmac) {
  BCRYPT_ALG_HANDLE alg = nullptr;
  if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr,
                                                  hmac ? BCRYPT_ALG_HANDLE_HMAC_FLAG : 0)))
    return std::nullopt;
  KeyBytes out{};
  bool ok = false;
  BCRYPT_HASH_HANDLE h = nullptr;
  if (BCRYPT_SUCCESS(BCryptCreateHash(alg, &h, nullptr, 0, hmac ? const_cast<PUCHAR>(key) : nullptr,
                                      hmac ? static_cast<ULONG>(key_len) : 0, 0))) {
    ok = BCRYPT_SUCCESS(BCryptHashData(h, const_cast<PUCHAR>(msg), static_cast<ULONG>(msg_len), 0)) &&
         BCRYPT_SUCCESS(BCryptFinishHash(h, out.data(), static_cast<ULONG>(out.size()), 0));
    BCryptDestroyHash(h);
  }
  BCryptCloseAlgorithmProvider(alg, 0);
  if (!ok) return std::nullopt;
  return out;
}

// AES-GCM in one call (encrypt: in = plain, out = ciphertext, tag written; decrypt: in = ciphertext,
// out = plain, tag checked).
bool AesGcm(bool encrypt, const KeyBytes& key, const std::uint8_t* nonce12, const std::uint8_t* aad,
            std::size_t aad_len, const std::uint8_t* in, std::size_t len, std::uint8_t* out, std::uint8_t* tag) {
  BCRYPT_ALG_HANDLE alg = nullptr;
  if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_AES_ALGORITHM, nullptr, 0))) return false;
  bool ok = false;
  BCRYPT_KEY_HANDLE k = nullptr;
  if (BCRYPT_SUCCESS(BCryptSetProperty(alg, BCRYPT_CHAINING_MODE, reinterpret_cast<PUCHAR>(
                                           const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)),
                                       sizeof(BCRYPT_CHAIN_MODE_GCM), 0)) &&
      BCRYPT_SUCCESS(BCryptGenerateSymmetricKey(alg, &k, nullptr, 0, const_cast<PUCHAR>(key.data()),
                                                static_cast<ULONG>(key.size()), 0))) {
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce = const_cast<PUCHAR>(nonce12);
    info.cbNonce = 12;
    info.pbAuthData = const_cast<PUCHAR>(aad);
    info.cbAuthData = static_cast<ULONG>(aad_len);
    info.pbTag = tag;
    info.cbTag = static_cast<ULONG>(kTagSize);
    ULONG done = 0;
    // BCrypt rejects a null buffer even for zero bytes; point at the tag then (nothing is written).
    PUCHAR src = len ? const_cast<PUCHAR>(in) : tag;
    PUCHAR dst = len ? out : tag;
    const NTSTATUS st = encrypt ? BCryptEncrypt(k, src, static_cast<ULONG>(len), &info, nullptr, 0, dst,
                                                static_cast<ULONG>(len), &done, 0)
                                : BCryptDecrypt(k, src, static_cast<ULONG>(len), &info, nullptr, 0, dst,
                                                static_cast<ULONG>(len), &done, 0);
    ok = BCRYPT_SUCCESS(st) && done == len;
    BCryptDestroyKey(k);
  }
  BCryptCloseAlgorithmProvider(alg, 0);
  return ok;
}

// Header: magic, type, direction, reserved, id, seq.
void PutHeader(std::uint8_t* h, const char magic[4], std::uint8_t type, std::uint8_t dir, std::uint64_t id,
               std::uint32_t seq) {
  std::memcpy(h, magic, 4);
  h[4] = type;
  h[5] = dir;
  h[6] = 0;
  h[7] = 0;
  Put64(h + 8, id);
  Put32(h + 16, seq);
}

std::uint8_t DirectionOf(PacketType t) { return t == PacketType::Pong ? kDirToWindows : kDirToMac; }
const KeyBytes& KeyFor(const Key& key, std::uint8_t dir) { return dir == kDirToWindows ? key.to_windows : key.to_mac; }
bool KnownType(std::uint8_t t) { return t >= 1 && t <= 5; }

std::string Lower(std::string_view s) {
  std::string out(s);
  for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

}  // namespace

std::optional<KeyBytes> HmacSha256(const std::uint8_t* key, std::size_t key_len, const std::uint8_t* msg,
                                   std::size_t msg_len) {
  return BcryptHash(key, key_len, msg, msg_len, true);
}

std::optional<KeyBytes> Sha256(const std::uint8_t* msg, std::size_t len) {
  return BcryptHash(nullptr, 0, msg, len, false);
}

std::optional<KeyBytes> Pbkdf2Sha256(std::string_view password, std::string_view salt, std::uint32_t iterations) {
  if (iterations == 0) return std::nullopt;
  BCRYPT_ALG_HANDLE alg = nullptr;
  if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG)))
    return std::nullopt;
  KeyBytes out{};
  const NTSTATUS st = BCryptDeriveKeyPBKDF2(
      alg, reinterpret_cast<PUCHAR>(const_cast<char*>(password.data())), static_cast<ULONG>(password.size()),
      reinterpret_cast<PUCHAR>(const_cast<char*>(salt.data())), static_cast<ULONG>(salt.size()), iterations,
      out.data(), static_cast<ULONG>(out.size()), 0);
  BCryptCloseAlgorithmProvider(alg, 0);
  if (!BCRYPT_SUCCESS(st)) return std::nullopt;
  return out;
}

bool AesGcmSeal(const KeyBytes& key, const std::uint8_t* nonce12, const std::uint8_t* aad, std::size_t aad_len,
                const std::uint8_t* plain, std::size_t plain_len, std::uint8_t* out) {
  return AesGcm(true, key, nonce12, aad, aad_len, plain, plain_len, out, out + plain_len);
}

bool AesGcmOpen(const KeyBytes& key, const std::uint8_t* nonce12, const std::uint8_t* aad, std::size_t aad_len,
                const std::uint8_t* in, std::size_t in_len, std::uint8_t* plain) {
  if (in_len < kTagSize) return false;
  const std::size_t n = in_len - kTagSize;
  std::uint8_t tag[kTagSize];
  std::memcpy(tag, in + n, kTagSize);
  if (AesGcm(false, key, nonce12, aad, aad_len, in, n, plain, tag)) return true;
  if (n) std::memset(plain, 0, n);
  return false;
}

std::string NormalizePairingCode(std::string_view code) {
  std::string out;
  for (char c : code) {
    if (c == '-' || c == ' ' || c == '\t') continue;
    out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
  }
  return out;
}

Key KeyFromMaster(const KeyBytes& master) {
  const auto a = HmacSha256(master.data(), master.size(), reinterpret_cast<const std::uint8_t*>(kLabelToMac),
                            sizeof(kLabelToMac) - 1);
  const auto b = HmacSha256(master.data(), master.size(), reinterpret_cast<const std::uint8_t*>(kLabelToWindows),
                            sizeof(kLabelToWindows) - 1);
  if (!a || !b) return Key{};
  return Key{*a, *b, true};
}

Key DeriveKey(std::string_view pairing_code, std::uint32_t iterations) {
  const std::string norm = NormalizePairingCode(pairing_code);
  if (norm.empty()) return Key{};
  // PBKDF2 costs a few hundred ms: keep the last few results (the receiver calls this on every
  // settings change, the tests with the same few codes).
  static std::mutex mu;
  static std::deque<std::pair<std::pair<std::string, std::uint32_t>, Key>> cache;
  {
    std::lock_guard lock(mu);
    for (const auto& e : cache)
      if (e.first.first == norm && e.first.second == iterations) return e.second;
  }
  const auto master = Pbkdf2Sha256(norm, std::string_view(kSalt, sizeof(kSalt) - 1), iterations);
  if (!master) return Key{};
  const Key key = KeyFromMaster(*master);
  if (!key.valid) return key;
  std::lock_guard lock(mu);
  cache.emplace_back(std::make_pair(norm, iterations), key);
  if (cache.size() > 4) cache.pop_front();
  return key;
}

std::optional<Wire> Encode(const Packet& p, const Key& key) {
  const auto type = static_cast<std::uint8_t>(p.type);
  if (!key.valid || !KnownType(type)) return std::nullopt;
  const std::uint8_t dir = DirectionOf(p.type);
  Wire w{};
  const std::uint64_t id = dir == kDirToWindows ? p.agent_nonce : p.session;
  const std::uint32_t seq = dir == kDirToWindows ? p.wire_seq : p.seq;
  PutHeader(w.data(), kMagic, type, dir, id, seq);
  std::uint8_t body[kBodySize];
  body[0] = type;
  body[1] = p.buttons;
  body[2] = p.click_count;
  body[3] = p.flags;
  Put64(body + 4, p.session);
  Put64(body + 12, p.agent_nonce);
  Put32(body + 20, p.seq);
  PutF(body + 24, p.x);
  PutF(body + 28, p.y);
  PutF(body + 32, p.scroll_dx);
  PutF(body + 36, p.scroll_dy);
  Put16(body + 40, p.display_w);
  Put16(body + 42, p.display_h);
  const bool ok = AesGcmSeal(KeyFor(key, dir), w.data() + 8, w.data(), kHeaderSize, body, kBodySize,
                             w.data() + kHeaderSize);
  SecureZeroMemory(body, sizeof(body));
  if (!ok) return std::nullopt;
  return w;
}

bool Decode(const std::uint8_t* data, std::size_t size, const Key& key, Packet& out) {
  if (!data || !key.valid || size != kPacketSize || std::memcmp(data, kMagic, 4) != 0) return false;
  const std::uint8_t type = data[4], dir = data[5];
  if (!KnownType(type) || dir != DirectionOf(static_cast<PacketType>(type)) || data[6] || data[7]) return false;
  std::uint8_t body[kBodySize];
  if (!AesGcmOpen(KeyFor(key, dir), data + 8, data, kHeaderSize, data + kHeaderSize, kBodySize + kTagSize, body))
    return false;
  Packet p;
  p.type = static_cast<PacketType>(type);
  p.buttons = body[1];
  p.click_count = body[2];
  p.flags = body[3];
  p.session = Get64(body + 4);
  p.agent_nonce = Get64(body + 12);
  p.seq = Get32(body + 20);
  p.x = GetF(body + 24);
  p.y = GetF(body + 28);
  p.scroll_dx = GetF(body + 32);
  p.scroll_dy = GetF(body + 36);
  p.display_w = Get16(body + 40);
  p.display_h = Get16(body + 42);
  const std::uint64_t id = Get64(data + 8);
  const std::uint32_t seq = Get32(data + 16);
  bool consistent = body[0] == type;
  if (dir == kDirToWindows) {
    consistent = consistent && p.agent_nonce == id;
    p.wire_seq = seq;
  } else {
    consistent = consistent && p.session == id && p.seq == seq;
  }
  SecureZeroMemory(body, sizeof(body));
  if (!consistent) return false;
  out = p;
  return true;
}

std::vector<std::uint8_t> EncodeDisplayList(const DisplayList& l, const Key& key) {
  if (!key.valid) return {};
  nlohmann::json arr = nlohmann::json::array();
  for (const auto& d : l.displays)
    arr.push_back({{"id", d.id}, {"name", d.name}, {"w", d.w}, {"h", d.h}, {"pw", d.pw}, {"ph", d.ph},
                   {"builtin", d.builtin}, {"main", d.main}, {"mirrors", d.mirrors}});
  const std::string json = nlohmann::json{{"displays", arr}}.dump();
  const std::size_t body_len = kListBodyHeader + json.size();
  if (kHeaderSize + body_len + kTagSize > kMaxDisplayListSize) return {};
  std::vector<std::uint8_t> body(body_len);
  Put64(&body[0], l.session);
  Put32(&body[8], l.version);
  Put16(&body[12], static_cast<std::uint16_t>(json.size()));
  std::memcpy(&body[kListBodyHeader], json.data(), json.size());
  std::vector<std::uint8_t> b(kHeaderSize + body_len + kTagSize);
  PutHeader(b.data(), kListMagic, 0, kDirToWindows, l.agent_nonce, l.wire_seq);
  if (!AesGcmSeal(key.to_windows, b.data() + 8, b.data(), kHeaderSize, body.data(), body.size(), b.data() + kHeaderSize))
    return {};
  return b;
}

bool DecodeDisplayList(const std::uint8_t* data, std::size_t size, const Key& key, DisplayList& out) {
  if (!data || !key.valid || size < kHeaderSize + kListBodyHeader + kTagSize || size > kMaxDisplayListSize ||
      std::memcmp(data, kListMagic, 4) != 0 || data[4] != 0 || data[5] != kDirToWindows || data[6] || data[7])
    return false;
  const std::size_t body_len = size - kHeaderSize - kTagSize;
  std::vector<std::uint8_t> body(body_len);
  if (!AesGcmOpen(key.to_windows, data + 8, data, kHeaderSize, data + kHeaderSize, body_len + kTagSize, body.data()))
    return false;
  const std::size_t len = Get16(&body[12]);
  if (kListBodyHeader + len != body_len) return false;
  DisplayList l;
  l.session = Get64(&body[0]);
  l.version = Get32(&body[8]);
  l.agent_nonce = Get64(data + 8);
  l.wire_seq = Get32(data + 16);
  try {
    const auto j = nlohmann::json::parse(reinterpret_cast<const char*>(&body[kListBodyHeader]),
                                         reinterpret_cast<const char*>(&body[kListBodyHeader]) + len);
    for (const auto& e : j.at("displays")) {
      MacDisplay d;
      d.id = e.value("id", 0u);
      d.name = e.value("name", std::string());
      d.w = e.value("w", 0);
      d.h = e.value("h", 0);
      d.pw = e.value("pw", 0);
      d.ph = e.value("ph", 0);
      d.builtin = e.value("builtin", false);
      d.main = e.value("main", false);
      d.mirrors = e.value("mirrors", 0u);
      if (d.id != 0) l.displays.push_back(std::move(d));
    }
  } catch (const std::exception&) {
    return false;
  }
  out = std::move(l);
  return true;
}

std::uint32_t AutoDisplay(const std::vector<MacDisplay>& displays, std::string_view receiver_name) {
  const std::string want = Lower(receiver_name);
  if (!want.empty()) {
    for (const auto& d : displays)
      if (Lower(d.name) == want) return d.id;
    for (const auto& d : displays)
      if (!d.name.empty() && Lower(d.name).find(want) != std::string::npos) return d.id;
  }
  for (const auto& d : displays)
    if (!d.builtin && Lower(d.name).find("airplay") != std::string::npos) return d.id;
  return 0;
}

}  // namespace mar::input
