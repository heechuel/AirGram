#pragma once
#include <cstdint>
#include <string>

#include <nlohmann/json_fwd.hpp>

namespace mar {

// Auto = every usable interface, wired first. Wired = Ethernet + Thunderbolt bridge only.
enum class BindMode { Auto, Thunderbolt, WiFi, Wired };
enum class MdnsBackend { DnsApi, Bonjour, Embedded };

struct Config {
  std::string device_name;          // shown in the macOS Screen Mirroring list
  BindMode bind_mode = BindMode::Auto;
  MdnsBackend mdns_backend = MdnsBackend::DnsApi;
  std::uint16_t airplay_port = 7000;

  // Display parameters reported to the sender (/info "displays").
  // display_auto: advertise the resolution of the monitor showing the window (detected_*), clamped
  // by ClampAirPlayResolution; display_width/height then hold that value. false = manual preset.
  bool display_auto = true;
  int display_width = 1920;
  int display_height = 1080;
  int refresh_rate = 60;
  int max_fps = 60;
  bool h265 = false;                // advertise HEVC support (feature bit 42)
  // MVP 5 (docs/mvp5-portrait-design.md). auto_portrait: with display_auto, a portrait monitor
  // (2-in-1 turned upright) is advertised portrait, so the Mac adds a portrait display.
  bool auto_portrait = true;
  int video_rotation = 0;           // receiver-side picture rotation, clockwise: 0 / 90 / 180 / 270
  bool rotate_to_fill = false;      // add 90 deg when the picture and the window differ in orientation

  // Media pipeline.
  bool hw_decode = true;            // FFmpeg D3D11VA; false = software decode
  bool vsync = true;
  // false = low-latency direct mode: show each frame as soon as it is decoded (no PTS wait, no
  // drop except older queued frames), Present(0). Used to separate network delay from sync issues.
  bool video_sync = true;
  int late_drop_ms = 50;            // drop video frames later than this
  int av_latency_ms = 100;          // common playout delay for audio and video
  int audio_offset_ms = 0;          // extra audio delay (+) or advance (-), -500..500
  std::string protocol_log_level = "info";  // error|warning|info|debug

  // Audio output (MVP 3). Empty id = follow the Windows default output device.
  std::string audio_device_id;      // IMMDevice id (UTF-8)
  std::string audio_device_name;    // last known friendly name, shown while the device is absent
  bool audio_muted = false;

  // Session / window (MVP 3).
  bool block_new_connections = false;  // refuse new senders; the current one keeps streaming
  bool always_on_top = false;
  bool show_hud = false;
  bool idle_screen = true;  // waiting / home screen while no video is shown (1.2)

  // Touch / pen control of the Mac (MVP 4, docs/mvp4-touch-design.md). Off by default.
  bool touch_control = false;
  int touch_port = 47800;           // UDP port of mac-touch-agent
  std::string touch_token;          // pairing code shown by mac-touch-agent (XXXX-XXXX-XXXX)
  // Mac display the touches land on: CGDirectDisplayID, 0 = automatic (AirPlay display first).
  // The name finds the same screen again if macOS gives it a new ID.
  std::uint32_t touch_display_id = 0;
  std::string touch_display_name;

  // Keyboard forwarding to the Mac (MVP 6, docs/mvp6-keyboard-design.md). Independent of
  // touch_control; shares the pairing code, port and agent connection. Off by default.
  bool keyboard_control = false;
  bool keyboard_swap_ctrl_cmd = true;        // Ctrl -> Command (else Control); Alt -> Option
  std::string keyboard_hangul = "mac_switch";  // 한/영 key: input::HangulMode strings (keyboard_map.h)
  bool keyboard_right_alt_hangul = true;     // right Alt is a 한/영 key (else right Option)

  // Network (Wi-Fi media streaming mode while a sender is connected, see net/wifi_streaming.h).
  bool wifi_streaming_mode = true;

  // After sleep: relaunch the app (fresh process, same window place / settings) instead of
  // restarting the server inside the running process. See main.cpp RelaunchAfterResume.
  bool resume_relaunch = true;

  // Identity, generated on first run and then kept stable.
  std::string device_id;            // "AA:BB:CC:DD:EE:FF" (MAC of a physical adapter)
  std::string pi;                   // UUID of this receiver instance

  // Runtime only (not saved): filled by the protocol layer.
  std::string pk;                   // 64 hex chars, Ed25519 public key of the pairing identity
  std::string features = "0x5A7FFEE6,0x0";
  int detected_width = 0;           // clamped monitor resolution (0 = not detected)
  int detected_height = 0;
};

const char* ToString(BindMode m);
const char* ToString(MdnsBackend b);

std::wstring ConfigPath();
std::wstring AppDataDir();  // %APPDATA%\my-airplay-receiver

// Loads config.json (creating defaults and identity values when missing) and writes it back.
Config LoadOrCreateConfig();
bool SaveConfig(const Config& cfg);

// Pure conversions (no file access, no identity generation); used by Load/Save and the tests.
// Values are clamped to their valid ranges.
Config ConfigFromJson(const nlohmann::json& j);
nlohmann::json ConfigToJson(const Config& cfg);

// True when a and b differ in a setting the AirPlay server only picks up at (re)start: the
// display size / FPS / HEVC reported to the sender and the advertised device name.
bool NeedsServerRestart(const Config& a, const Config& b);

// display_auto: copies detected_width/height (when known) into display_width/height.
void ApplyAutoDisplay(Config& cfg);

// Manual display size from config.json: landscape 640..3840 x 360..2160, portrait 360..2160 x
// 640..3840 (MVP 5).
void ClampDisplaySize(int& w, int& h);
// 0 / 90 / 180 / 270 (other values rounded down to a quarter turn, negative values wrapped).
int NormalizeRotation(int degrees);

}  // namespace mar
