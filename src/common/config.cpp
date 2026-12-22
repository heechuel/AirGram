#include "common/config.h"

#include <winsock2.h>
#include <windows.h>
#include <bcrypt.h>
#include <iphlpapi.h>
#include <rpc.h>
#include <shlobj.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <vector>

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include "common/strings.h"

namespace mar {
namespace {

std::string RandomHex(size_t nbytes) {
  std::vector<std::uint8_t> buf(nbytes);
  if (BCryptGenRandom(nullptr, buf.data(), static_cast<ULONG>(buf.size()),
                      BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
    spdlog::error("BCryptGenRandom failed");
  }
  return ToHex(buf);
}

std::string NewUuid() {
  UUID id{};
  UuidCreate(&id);
  RPC_CSTR s = nullptr;
  std::string out;
  if (UuidToStringA(&id, &s) == RPC_S_OK) {
    out = reinterpret_cast<char*>(s);
    RpcStringFreeA(&s);
  }
  return out;
}

std::string DefaultDeviceName() {
  wchar_t buf[MAX_COMPUTERNAME_LENGTH + 1] = {};
  DWORD n = MAX_COMPUTERNAME_LENGTH + 1;
  if (GetComputerNameW(buf, &n)) return WideToUtf8(buf) + " AirPlay";
  return "my-airplay-receiver";
}

// Picks a stable MAC: Wi-Fi first, then any physical Ethernet adapter. Falls back to a random,
// locally administered address.
std::string PickDeviceId() {
  ULONG size = 32 * 1024;
  std::vector<std::uint8_t> buf(size);
  auto* addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
  if (GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_SKIP_UNICAST | GAA_FLAG_SKIP_ANYCAST |
                                          GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                           nullptr, addrs, &size) == ERROR_BUFFER_OVERFLOW) {
    buf.resize(size);
    addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
    GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_SKIP_UNICAST | GAA_FLAG_SKIP_ANYCAST |
                                        GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                         nullptr, addrs, &size);
  }
  const IP_ADAPTER_ADDRESSES* best = nullptr;
  for (auto* a = addrs; a; a = a->Next) {
    if (a->PhysicalAddressLength != 6) continue;
    std::wstring desc = a->Description ? a->Description : L"";
    if (desc.find(L"Virtual") != std::wstring::npos || desc.find(L"VPN") != std::wstring::npos)
      continue;
    if (a->IfType == IF_TYPE_IEEE80211) { best = a; break; }
    if (!best && a->IfType == IF_TYPE_ETHERNET_CSMACD) best = a;
  }
  std::array<std::uint8_t, 6> mac{};
  if (best) {
    std::copy_n(best->PhysicalAddress, 6, mac.begin());
  } else {
    BCryptGenRandom(nullptr, mac.data(), 6, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    mac[0] = static_cast<std::uint8_t>((mac[0] & 0xFE) | 0x02);
  }
  std::string hex = ToHex(mac, true), out;
  for (size_t i = 0; i < 6; ++i) {
    if (i) out.push_back(':');
    out.append(hex, i * 2, 2);
  }
  return out;
}

BindMode ParseBindMode(const std::string& s) {
  if (s == "thunderbolt") return BindMode::Thunderbolt;
  if (s == "wifi") return BindMode::WiFi;
  if (s == "wired") return BindMode::Wired;
  return BindMode::Auto;
}

MdnsBackend ParseBackend(const std::string& s) {
  if (s == "bonjour") return MdnsBackend::Bonjour;
  if (s == "embedded") return MdnsBackend::Embedded;
  return MdnsBackend::DnsApi;
}


}  // namespace

const char* ToString(BindMode m) {
  switch (m) {
    case BindMode::Thunderbolt: return "thunderbolt";
    case BindMode::WiFi: return "wifi";
    case BindMode::Wired: return "wired";
    default: return "auto";
  }
}

const char* ToString(MdnsBackend b) {
  switch (b) {
    case MdnsBackend::Bonjour: return "bonjour";
    case MdnsBackend::Embedded: return "embedded";
    default: return "dnsapi";
  }
}


std::wstring AppDataDir() {
  PWSTR base = nullptr;
  std::wstring path;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &base))) {
    path = std::wstring(base) + L"\\my-airplay-receiver";
  }
  CoTaskMemFree(base);
  return path;
}

std::wstring ConfigPath() {
  const std::wstring dir = AppDataDir();
  return dir.empty() ? dir : dir + L"\\config.json";
}

Config ConfigFromJson(const nlohmann::json& j) {
  Config cfg;
  cfg.device_name = j.value("device_name", std::string());
  cfg.bind_mode = ParseBindMode(j.value("bind_mode", std::string("auto")));
  cfg.mdns_backend = ParseBackend(j.value("mdns_backend", std::string("dnsapi")));
  cfg.airplay_port = j.value("airplay_port", static_cast<std::uint16_t>(7000));
  cfg.display_auto = j.value("display_auto", true);
  cfg.display_width = j.value("display_width", 1920);
  cfg.display_height = j.value("display_height", 1080);
  ClampDisplaySize(cfg.display_width, cfg.display_height);
  cfg.auto_portrait = j.value("auto_portrait", true);
  cfg.video_rotation = NormalizeRotation(j.value("video_rotation", 0));
  cfg.rotate_to_fill = j.value("rotate_to_fill", false);
  cfg.refresh_rate = std::clamp(j.value("refresh_rate", 60), 24, 120);
  cfg.max_fps = std::clamp(j.value("max_fps", 60), 15, 60);
  cfg.h265 = j.value("h265", false);
  cfg.hw_decode = j.value("hw_decode", true);
  cfg.vsync = j.value("vsync", true);
  cfg.video_sync = j.value("video_sync", true);
  cfg.late_drop_ms = std::clamp(j.value("late_drop_ms", 50), 10, 1000);
  cfg.av_latency_ms = std::clamp(j.value("av_latency_ms", 100), 0, 2000);
  cfg.audio_offset_ms = std::clamp(j.value("audio_offset_ms", 0), -500, 500);
  cfg.protocol_log_level = j.value("protocol_log_level", std::string("info"));
  cfg.audio_device_id = j.value("audio_device_id", std::string());
  cfg.audio_device_name = j.value("audio_device_name", std::string());
  cfg.audio_muted = j.value("audio_muted", false);
  cfg.block_new_connections = j.value("block_new_connections", false);
  cfg.always_on_top = j.value("always_on_top", false);
  cfg.show_hud = j.value("show_hud", false);
  cfg.idle_screen = j.value("idle_screen", true);
  cfg.touch_control = j.value("touch_control", false);
  cfg.touch_port = std::clamp(j.value("touch_port", 47800), 1024, 65535);
  cfg.touch_token = j.value("touch_token", std::string());
  cfg.touch_display_id = j.value("touch_display_id", 0u);
  cfg.touch_display_name = j.value("touch_display_name", std::string());
  cfg.keyboard_control = j.value("keyboard_control", false);
  cfg.keyboard_swap_ctrl_cmd = j.value("keyboard_swap_ctrl_cmd", true);
  cfg.keyboard_hangul = j.value("keyboard_hangul", std::string("mac_switch"));
  static const char* kHangulModes[] = {"ctrl_space", "caps_lock", "mac_switch", "cmd_space", "option_space",
                                       "shift_space", "right_command"};
  if (std::find(std::begin(kHangulModes), std::end(kHangulModes), cfg.keyboard_hangul) == std::end(kHangulModes))
    cfg.keyboard_hangul = "mac_switch";
  cfg.keyboard_right_alt_hangul = j.value("keyboard_right_alt_hangul", true);
  cfg.wifi_streaming_mode = j.value("wifi_streaming_mode", true);
  cfg.resume_relaunch = j.value("resume_relaunch", true);
  cfg.device_id = j.value("device_id", std::string());
  cfg.pi = j.value("pi", std::string());
  return cfg;
}

nlohmann::json ConfigToJson(const Config& cfg) {
  return nlohmann::json{
      {"device_name", cfg.device_name},
      {"bind_mode", ToString(cfg.bind_mode)},
      {"mdns_backend", ToString(cfg.mdns_backend)},
      {"airplay_port", cfg.airplay_port},
      {"display_auto", cfg.display_auto},
      {"display_width", cfg.display_width},
      {"display_height", cfg.display_height},
      {"auto_portrait", cfg.auto_portrait},
      {"video_rotation", cfg.video_rotation},
      {"rotate_to_fill", cfg.rotate_to_fill},
      {"refresh_rate", cfg.refresh_rate},
      {"max_fps", cfg.max_fps},
      {"h265", cfg.h265},
      {"hw_decode", cfg.hw_decode},
      {"vsync", cfg.vsync},
      {"video_sync", cfg.video_sync},
      {"late_drop_ms", cfg.late_drop_ms},
      {"av_latency_ms", cfg.av_latency_ms},
      {"audio_offset_ms", cfg.audio_offset_ms},
      {"protocol_log_level", cfg.protocol_log_level},
      {"audio_device_id", cfg.audio_device_id},
      {"audio_device_name", cfg.audio_device_name},
      {"audio_muted", cfg.audio_muted},
      {"block_new_connections", cfg.block_new_connections},
      {"always_on_top", cfg.always_on_top},
      {"show_hud", cfg.show_hud},
      {"idle_screen", cfg.idle_screen},
      {"touch_control", cfg.touch_control},
      {"touch_port", cfg.touch_port},
      {"touch_token", cfg.touch_token},
      {"touch_display_id", cfg.touch_display_id},
      {"touch_display_name", cfg.touch_display_name},
      {"keyboard_control", cfg.keyboard_control},
      {"keyboard_swap_ctrl_cmd", cfg.keyboard_swap_ctrl_cmd},
      {"keyboard_hangul", cfg.keyboard_hangul},
      {"keyboard_right_alt_hangul", cfg.keyboard_right_alt_hangul},
      {"wifi_streaming_mode", cfg.wifi_streaming_mode},
      {"resume_relaunch", cfg.resume_relaunch},
      {"device_id", cfg.device_id},
      {"pi", cfg.pi},
  };
}

bool NeedsServerRestart(const Config& a, const Config& b) {
  return a.display_width != b.display_width || a.display_height != b.display_height ||
         a.max_fps != b.max_fps || a.refresh_rate != b.refresh_rate || a.h265 != b.h265 ||
         a.device_name != b.device_name;
}

void ClampDisplaySize(int& w, int& h) {
  const bool portrait = h > w;  // decided before clamping: 100x300 stays portrait
  w = std::clamp(w, 360, 3840);
  h = std::clamp(h, 360, 3840);
  if (portrait) {
    w = std::min(w, 2160);
    h = std::max(h, 640);
  } else {
    w = std::max(w, 640);
    h = std::min(h, 2160);
  }
}

int NormalizeRotation(int degrees) {
  const int q = ((degrees % 360) + 360) % 360;
  return q - q % 90;
}

void ApplyAutoDisplay(Config& cfg) {
  if (cfg.display_auto && cfg.detected_width > 0 && cfg.detected_height > 0) {
    cfg.display_width = cfg.detected_width;
    cfg.display_height = cfg.detected_height;
  }
}

Config LoadOrCreateConfig() {
  nlohmann::json j = nlohmann::json::object();
  const std::wstring path = ConfigPath();
  {
    std::ifstream in(std::filesystem::path(path), std::ios::binary);
    if (in) {
      try {
        in >> j;
      } catch (const std::exception& e) {
        spdlog::warn("config.json parse error, using defaults: {}", e.what());
        j = nlohmann::json::object();
      }
    }
  }
  if (!j.is_object()) j = nlohmann::json::object();
  Config cfg = ConfigFromJson(j);
  if (cfg.device_name.empty()) cfg.device_name = DefaultDeviceName();
  if (cfg.device_id.size() != 17) cfg.device_id = PickDeviceId();
  if (cfg.pi.empty()) cfg.pi = NewUuid();
  cfg.pk = RandomHex(32);  // placeholder until the protocol layer loads the pairing key

  SaveConfig(cfg);
  return cfg;
}

// Writes to a temporary file and renames it over config.json, so a crash or power loss during a
// save (the settings panel saves often) never leaves a truncated file behind.
bool SaveConfig(const Config& cfg) {
  const std::wstring path = ConfigPath();
  if (path.empty()) return false;
  std::error_code ec;
  std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
  const std::wstring tmp = path + L".tmp";
  {
    std::ofstream out(std::filesystem::path(tmp), std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out << ConfigToJson(cfg).dump(2);
    if (!out) return false;
  }
  return MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
}

}  // namespace mar
