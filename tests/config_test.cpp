// MVP 3 settings: JSON round trip of the new fields, clamping, restart detection, bind modes and
// the audio endpoint enumeration (read-only smoke check). Never touches %APPDATA%\config.json.
#include <windows.h>

#include <cstdio>
#include <cstdlib>

#include <nlohmann/json.hpp>

#include "audio/audio_devices.h"
#include "common/config.h"
#include "common/display.h"
#include "net/network_monitor.h"

int main() {
  int failures = 0;
  auto check = [&](bool c, const char* what) {
    if (!c) {
      std::fprintf(stderr, "FAIL: %s\n", what);
      ++failures;
    }
  };

  // Round trip of every UI-editable field.
  mar::Config c;
  c.device_name = "거실 AirPlay";
  c.bind_mode = mar::BindMode::Wired;
  c.display_width = 2560;
  c.display_height = 1600;
  c.max_fps = 30;
  c.h265 = true;
  c.hw_decode = false;
  c.vsync = false;
  c.late_drop_ms = 120;
  c.av_latency_ms = 80;
  c.audio_offset_ms = -250;
  c.audio_device_id = "{0.0.0.00000000}.{abc}";
  c.audio_device_name = "스피커(USB Audio)";
  c.audio_muted = true;
  c.block_new_connections = true;
  c.always_on_top = true;
  c.show_hud = true;
  c.idle_screen = false;
  c.touch_control = true;
  c.touch_port = 47900;
  c.touch_token = "ABCD-EFGH-JKMN";
  c.touch_display_id = 0x4280A1C3;
  c.touch_display_name = "DESKTOP-EXAMPLE AirPlay";
  c.resume_relaunch = false;
  c.wifi_streaming_mode = false;
  c.device_id = "AA:BB:CC:DD:EE:FF";
  c.pi = "uuid";
  const mar::Config r = mar::ConfigFromJson(nlohmann::json::parse(mar::ConfigToJson(c).dump()));
  check(r.device_name == c.device_name, "device_name (UTF-8) round trip");
  check(r.bind_mode == mar::BindMode::Wired, "bind_mode wired round trip");
  check(r.display_width == 2560 && r.display_height == 1600 && r.max_fps == 30 && r.h265, "display round trip");
  check(!r.hw_decode && !r.vsync && r.late_drop_ms == 120 && r.av_latency_ms == 80, "video round trip");
  check(r.audio_offset_ms == -250 && r.audio_device_id == c.audio_device_id &&
            r.audio_device_name == c.audio_device_name && r.audio_muted,
        "audio round trip");
  check(r.block_new_connections && r.always_on_top && r.show_hud && !r.idle_screen, "session/window round trip");
  check(r.touch_control && r.touch_port == 47900 && r.touch_token == c.touch_token &&
            r.touch_display_id == 0x4280A1C3 && r.touch_display_name == c.touch_display_name &&
            !r.wifi_streaming_mode && !r.resume_relaunch,
        "touch / wifi round trip");
  check(r.device_id == c.device_id && r.pi == c.pi, "identity round trip");

  // Defaults for a config.json written by MVP 2 (new keys absent) and clamping.
  const mar::Config d = mar::ConfigFromJson(nlohmann::json{{"audio_offset_ms", 9000}, {"late_drop_ms", 1}});
  check(d.audio_device_id.empty() && !d.audio_muted && !d.block_new_connections && !d.always_on_top && !d.show_hud &&
            !d.touch_control && d.touch_port == 47800 && d.touch_token.empty() &&
            d.touch_display_id == 0 && d.touch_display_name.empty() && d.wifi_streaming_mode && d.resume_relaunch &&
            d.idle_screen,
        "new fields default off");
  check(d.audio_offset_ms == 500 && d.late_drop_ms == 10, "values clamped");

  // MVP 6: keyboard forwarding settings.
  check(!d.keyboard_control && d.keyboard_swap_ctrl_cmd && d.keyboard_hangul == "mac_switch" &&
            d.keyboard_right_alt_hangul,
        "keyboard defaults (off, Ctrl=Command, 한/영 = Mac 직접 전환, right Alt = 한/영)");
  {
    mar::Config k = c;
    k.keyboard_control = true;
    k.keyboard_swap_ctrl_cmd = false;
    k.keyboard_hangul = "right_command";
    k.keyboard_right_alt_hangul = false;
    const mar::Config kr = mar::ConfigFromJson(nlohmann::json::parse(mar::ConfigToJson(k).dump()));
    check(kr.keyboard_control && !kr.keyboard_swap_ctrl_cmd && kr.keyboard_hangul == "right_command" &&
              !kr.keyboard_right_alt_hangul,
          "keyboard round trip");
    check(mar::ConfigFromJson(nlohmann::json{{"keyboard_hangul", "bogus"}}).keyboard_hangul == "mac_switch",
          "unknown 한/영 mode -> mac_switch");
    for (const char* mode : {"ctrl_space", "right_command", "cmd_space", "option_space", "shift_space", "caps_lock"})
      check(mar::ConfigFromJson(nlohmann::json{{"keyboard_hangul", mode}}).keyboard_hangul == mode,
            mode);
  }
  check(mar::ConfigFromJson(nlohmann::json{{"bind_mode", "bogus"}}).bind_mode == mar::BindMode::Auto,
        "unknown bind mode -> auto");

  // MVP 5: portrait settings, round trip and defaults.
  check(d.auto_portrait && d.video_rotation == 0 && !d.rotate_to_fill, "portrait defaults (auto on, no rotation)");
  mar::Config p = c;
  p.auto_portrait = false;
  p.video_rotation = 270;
  p.rotate_to_fill = true;
  p.display_auto = false;
  p.display_width = 1080;
  p.display_height = 1920;
  const mar::Config pr = mar::ConfigFromJson(nlohmann::json::parse(mar::ConfigToJson(p).dump()));
  check(!pr.auto_portrait && pr.video_rotation == 270 && pr.rotate_to_fill, "portrait settings round trip");
  check(pr.display_width == 1080 && pr.display_height == 1920, "manual portrait 1080x1920 kept (tested on a Mac)");
  check(mar::ConfigFromJson(nlohmann::json{{"video_rotation", 100}}).video_rotation == 90, "rotation to a quarter turn");
  check(mar::ConfigFromJson(nlohmann::json{{"video_rotation", -90}}).video_rotation == 270, "negative rotation wrapped");
  check(mar::ConfigFromJson(nlohmann::json{{"video_rotation", 720}}).video_rotation == 0, "full turns dropped");
  auto clamped = [](int w, int h, int ew, int eh) {
    mar::ClampDisplaySize(w, h);
    return w == ew && h == eh;
  };
  check(clamped(1600, 2560, 1600, 2560), "portrait gram size kept");
  check(clamped(3000, 4000, 2160, 3840), "portrait clamped to 2160x3840");
  check(clamped(100, 300, 360, 640), "portrait minimum 360x640");
  check(clamped(5000, 3000, 3840, 2160), "landscape clamped to 3840x2160");
  check(clamped(300, 100, 640, 360), "landscape minimum 640x360");

  // Which changes need a server restart.
  mar::Config a = c, b = c;
  b.audio_offset_ms = 10;
  b.vsync = true;
  b.audio_device_id.clear();
  b.block_new_connections = false;
  b.touch_control = false;
  b.touch_token = "other";
  check(!mar::NeedsServerRestart(a, b), "runtime settings need no restart");
  b = c;
  b.display_width = 1920;
  check(mar::NeedsServerRestart(a, b), "resolution needs restart");
  b = c;
  b.max_fps = 60;
  check(mar::NeedsServerRestart(a, b), "fps needs restart");
  b = c;
  b.h265 = false;
  check(mar::NeedsServerRestart(a, b), "hevc needs restart");
  b = c;
  b.device_name = "다른 이름";
  check(mar::NeedsServerRestart(a, b), "name needs restart");

  // Automatic display size: physical monitor resolution, landscape, <= 3840x2160, even.
  auto size_is = [](mar::Size s, int w, int h) { return s.width == w && s.height == h; };
  check(size_is(mar::ClampAirPlayResolution(1920, 1080), 1920, 1080), "FHD kept");
  check(size_is(mar::ClampAirPlayResolution(2560, 1600), 2560, 1600), "WQXGA kept");
  check(size_is(mar::ClampAirPlayResolution(3840, 2160), 3840, 2160), "4K kept");
  check(size_is(mar::ClampAirPlayResolution(3840, 2400), 3456, 2160), "16:10 4K+ capped by height, aspect kept");
  check(size_is(mar::ClampAirPlayResolution(5120, 2880), 3840, 2160), "5K capped to 4K");
  check(size_is(mar::ClampAirPlayResolution(3000, 2000), 3000, 2000), "3:2 within limit kept");
  check(size_is(mar::ClampAirPlayResolution(1366, 768), 1366, 768), "1366x768 kept");
  check(size_is(mar::ClampAirPlayResolution(1365, 767), 1364, 766), "odd sizes made even");
  check(size_is(mar::ClampAirPlayResolution(6000, 2000), 3840, 1280), "ultra-wide capped by width");
  check(size_is(mar::ClampAirPlayResolution(1080, 1920), 1920, 1080), "portrait monitor -> landscape (auto_portrait off)");
  // MVP 5: auto_portrait keeps a portrait monitor portrait, with the limits turned too.
  check(size_is(mar::ClampAirPlayResolution(1080, 1920, true), 1080, 1920), "portrait 1080x1920 kept");
  check(size_is(mar::ClampAirPlayResolution(1600, 2560, true), 1600, 2560), "gram 16 portrait kept");
  check(size_is(mar::ClampAirPlayResolution(2400, 3840, true), 2160, 3456), "portrait 4K+ capped by width, aspect kept");
  check(size_is(mar::ClampAirPlayResolution(2160, 5120, true), 1620, 3840), "tall portrait capped by height");
  check(size_is(mar::ClampAirPlayResolution(200, 320, true), 360, 640), "portrait minimum 360x640");
  check(size_is(mar::ClampAirPlayResolution(1919, 1081, true), 1918, 1080), "landscape unaffected by keep_portrait");
  check(size_is(mar::ClampAirPlayResolution(1081, 1921, true), 1080, 1920), "odd portrait made even");
  check(size_is(mar::ClampAirPlayResolution(320, 200), 640, 360), "minimum 640x360");
  check(size_is(mar::ClampAirPlayResolution(0, 0), 1920, 1080), "unknown -> 1920x1080");
  for (int w = 641; w <= 7681; w += 97) {
    const mar::Size s = mar::ClampAirPlayResolution(w, w * 9 / 16 + 1);
    if (s.width % 2 || s.height % 2 || s.width > 3840 || s.height > 2160) {
      check(false, "sweep: even and within 3840x2160");
      break;
    }
  }
  const mar::DisplayMode mode = mar::QueryWindowMonitorMode(nullptr);
  std::printf("primary monitor: %dx%d @ %d Hz -> AirPlay %dx%d\n", mode.width, mode.height, mode.refresh,
              mar::ClampAirPlayResolution(mode.width, mode.height).width,
              mar::ClampAirPlayResolution(mode.width, mode.height).height);
  check(mode.ok(), "primary monitor mode readable");
  // Physical pixels: unaffected by the DPI awareness of the caller (this test is DPI-unaware).
  DEVMODEW dm{};
  dm.dmSize = sizeof(dm);
  if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm))
    check(mode.width == static_cast<int>(dm.dmPelsWidth) && mode.height == static_cast<int>(dm.dmPelsHeight),
          "matches the current display mode");

  check(mar::ConfigFromJson(nlohmann::json::object()).display_auto, "display_auto defaults to on");
  check(!mar::ConfigFromJson(nlohmann::json{{"display_auto", false}}).display_auto, "manual preset kept");
  mar::Config ad;
  ad.detected_width = 2560;
  ad.detected_height = 1600;
  mar::ApplyAutoDisplay(ad);
  check(ad.display_width == 2560 && ad.display_height == 1600, "auto applies detected size");
  ad.display_auto = false;
  ad.display_width = 1280;
  ad.display_height = 720;
  mar::ApplyAutoDisplay(ad);
  check(ad.display_width == 1280 && ad.display_height == 720, "manual size not overwritten");
  check(!mar::ConfigToJson(ad).contains("detected_width"), "detected size not saved");

  // Paths (read only): %APPDATA%\my-airplay-receiver\config.json.
  const std::wstring path = mar::ConfigPath();
  const std::wstring tail = L"\\my-airplay-receiver\\config.json";
  check(path.size() > tail.size() && path.compare(path.size() - tail.size(), tail.size(), tail) == 0,
        "config path is %APPDATA%\\my-airplay-receiver\\config.json");

  // Bind modes.
  using mar::net::InterfaceKind;
  std::vector<mar::net::NetInterface> ifs(4);
  ifs[0].kind = InterfaceKind::WiFi;
  ifs[1].kind = InterfaceKind::Wired;
  ifs[2].kind = InterfaceKind::Thunderbolt;
  ifs[3].kind = InterfaceKind::Other;
  for (std::size_t i = 0; i < ifs.size(); ++i) ifs[i].if_index = static_cast<std::uint32_t>(i + 1);
  auto wired = mar::net::SelectInterfaces(ifs, mar::BindMode::Wired);
  check(wired.size() == 2 && wired[0].kind == InterfaceKind::Thunderbolt && wired[1].kind == InterfaceKind::Wired,
        "wired = thunderbolt + ethernet");
  auto autosel = mar::net::SelectInterfaces(ifs, mar::BindMode::Auto);
  check(autosel.size() == 3 && autosel.back().kind == InterfaceKind::WiFi, "auto = wired first, wifi last");
  check(mar::net::SelectInterfaces(ifs, mar::BindMode::WiFi).size() == 1, "wifi only");

  // Audio endpoints: read-only smoke check (machines without audio hardware return an empty list).
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  const auto devs = mar::audio::EnumerateOutputDevices();
  int defaults = 0;
  for (const auto& dv : devs) {
    check(!dv.id.empty() && !dv.name.empty(), "device has id and name");
    defaults += dv.is_default ? 1 : 0;
  }
  check(devs.empty() || (defaults == 1 && devs.front().is_default), "exactly one default, listed first");
  std::printf("audio endpoints: %zu\n", devs.size());
  for (const auto& dv : devs) std::printf("  %s%s\n", dv.name.c_str(), dv.is_default ? " (default)" : "");
  CoUninitialize();

  if (!failures) std::puts("config_test: all checks passed");
  return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
