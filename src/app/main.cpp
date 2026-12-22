// my-airplay-receiver, MVP 3: AirPlay mirroring receiver with settings panel (F1), statistics HUD
// (F3), WASAPI output device selection, system tray and keyboard shortcuts.
#include <winsock2.h>
#include <windows.h>
#include <imm.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <spdlog/spdlog.h>

#include "audio/audio_devices.h"
#include "audio/audio_player.h"
#include "common/config.h"
#include "common/display.h"
#include "common/log.h"
#include "common/strings.h"
#include "discovery/dnsapi_advertiser.h"
#include "input/gesture_engine.h"
#include "input/keyboard_map.h"
#include "input/touch_sender.h"
#include "net/wifi_streaming.h"
#include "input/video_geometry.h"
#include "net/network_monitor.h"
#include "protocol/airplay_server.h"
#include "sync/media_clock.h"
#include "ui/overlay.h"
#include "video/video_renderer.h"

namespace {

constexpr UINT WM_APP_LOG = WM_APP + 1;
constexpr UINT WM_APP_NETCHANGE = WM_APP + 2;
constexpr UINT WM_APP_RESTART_SERVER = WM_APP + 3;   // connection reset reported by the protocol layer
constexpr UINT WM_APP_UI_ACTION = WM_APP + 4;        // lParam: ui::UiAction* (owned by the receiver)
constexpr UINT WM_APP_TRAY = WM_APP + 5;
constexpr UINT WM_APP_AUDIO_DEVICES = WM_APP + 6;    // endpoint list / default device changed
constexpr UINT WM_APP_SERVER_STARTED = WM_APP + 7;   // wParam: ok, lParam: Config* (owned by the receiver)
constexpr UINT_PTR kDebounceTimer = 1;
constexpr UINT_PTR kStatsTimer = 2;
constexpr UINT_PTR kRestartTimer = 3;
constexpr UINT_PTR kSaveTimer = 4;
constexpr UINT_PTR kTouchTimer = 5;    // gesture long-press / keep-alive clock while touch control is on
constexpr UINT kTouchTickMs = 30;
constexpr UINT_PTR kResumeTimer = 6;   // restart after sleep, once the network adapter is back
constexpr UINT_PTR kResumeCheckTimer = 7;
constexpr UINT_PTR kPairTimer = 8;     // F1 "페어링": refresh the panel status quickly until the agent answers
constexpr UINT_PTR kDisplayTimer = 9;  // MVP 5: WM_DISPLAYCHANGE debounce (2-in-1 rotation)
constexpr UINT kDisplayDebounceMs = 800;
constexpr UINT kPairTickMs = 150;
constexpr int kPairTicks = 20;        // 3 s
constexpr UINT kResumeDelayMs = 2500;   // USB Wi-Fi (NX-AC1300) and the IP stack need 2-3 s after resume
// After a resume the Windows mDNS responder (DNS Client service) can drop registrations made in its
// first seconds (seen 2026-12-08: _raop withdraw returned 9701 = record does not exist, and the
// Mac never connected), so the services are registered again at these points after the restart.
constexpr UINT kResumeRefreshMs[] = {10000, 20000, 30000};  // +10 s, +30 s, +60 s
constexpr int kResumeRefreshCount = 3;
constexpr UINT WM_SERVER_STOPPED_WP = 2;  // WM_APP_SERVER_STARTED wParam: stopped (sleep), no Config
constexpr UINT kDebounceMs = 2000;  // wait for addresses to settle
constexpr UINT kSaveDelayMs = 400;  // settings panel sliders fire every frame; save once they settle
constexpr int kMaxLogLines = 3000;
constexpr UINT kTrayId = 1;

enum TrayCmd : UINT { kCmdShow = 100, kCmdSettings, kCmdHud, kCmdDisconnect, kCmdBlock, kCmdExit };

struct App {
  HWND hwnd = nullptr;     // video window
  HWND log_wnd = nullptr;  // log window
  HWND list = nullptr;
  mar::Config cfg;         // desired settings (what config.json holds)
  mar::Config active_cfg;  // settings the running AirPlay server was started with
  mar::sync::MediaClock clock;
  mar::ui::Overlay overlay;  // declared before video: the render thread uses it until video shuts down
  mar::video::VideoRenderer video;
  mar::audio::AudioPlayer audio;
  mar::protocol::AirPlayServer server;
  mar::input::TouchSender touch;  // MVP 4: gestures -> mac-touch-agent (UDP)
  mar::input::GestureEngine gestures{[this](const mar::input::PointerState& s) { touch.SendState(s); }};
  mar::input::KeyboardState keys;  // MVP 6: keys held on the Mac (docs/mvp6-keyboard-design.md)
  bool ime_detached = false;       // the video window's IME context is detached while forwarding
  bool keys_forwarding = false;    // forwarding was active at the last check (logged on change)
  int hangul_logs = 0;  // 한/영 presses logged so far (the first few, to see how this keyboard reports it)
  std::unique_ptr<mar::discovery::IMdnsAdvertiser> advertiser;
  mar::net::NetworkMonitor monitor;
  mar::net::WifiStreamingMode wifi;  // on while a sender is connected (cfg.wifi_streaming_mode)
  std::string advertised_key;
  std::vector<mar::ui::HudInfo::NetInterface> advertised_ifaces;  // shown on the idle screen
  bool fullscreen = false;
  WINDOWPLACEMENT placement{sizeof(WINDOWPLACEMENT)};
  std::uint64_t last_presented = 0;
  std::int64_t last_stats_ns = 0;
  std::int64_t idle_since_ns = 0;  // since when no mirroring stream is active (0 = streaming)

  // Server restarts run on a worker thread: stopping UxPlay can take seconds and must not freeze
  // the window. Only the window thread starts workers and reads these flags.
  std::thread server_worker;
  bool server_busy = false;
  bool restart_pending = false;
  bool auto_restart_failed = false;

  // Sleep / lid close (WM_POWERBROADCAST). While suspended nothing restarts or re-advertises.
  bool suspended = false;
  bool resume_pending = false;   // resume seen, waiting kResumeDelayMs
  bool resume_restart = false;   // the next server start is the one after a resume (log its outcome)
  int resume_refresh_step = 0;  // forced mDNS refreshes done since the last resume
  int pair_ticks = 0;  // kPairTimer ticks left
  std::int64_t suspend_ms = 0;
  HPOWERNOTIFY power_notify = nullptr;

  UINT taskbar_created = 0;
  bool tray_added = false;
  std::wstring tray_tip;

  // MVP 5 portrait rotation (docs/mvp5-portrait-design.md).
  enum class Notice { None, Orientation, Fallback };
  Notice notice = Notice::None;          // notice bar shown by the last UpdateStats
  bool monitor_portrait = false;         // orientation of the window's monitor at the last check
  bool portrait_fallback = false;        // a Mac sent landscape for a portrait size: advertise landscape
  int landscape_ticks = 0;               // stats ticks with such a landscape picture
  std::int64_t fallback_notice_until_ns = 0;
  std::string notice_dismissed;          // display size whose orientation notice was put off
  bool notice_touch = false;             // a touch / pen contact started on the notice bar ...
  UINT32 notice_pointer = 0;             // ... this one: it goes to the bar (mouse promotion) until it lifts
};

App* g_app = nullptr;

void ReleaseKeys(App& app, const char* reason);  // MVP 6, see "Keyboard forwarding" below

void AppendLog(const std::string& line) {
  if (!g_app || !g_app->log_wnd) return;
  auto* copy = new std::string(line);
  if (!PostMessageW(g_app->log_wnd, WM_APP_LOG, 0, reinterpret_cast<LPARAM>(copy))) delete copy;
}

std::string InterfacesKey(const std::vector<mar::net::NetInterface>& v, std::uint16_t port) {
  std::string key = std::to_string(port) + "|";
  for (const auto& ni : v) key += std::to_string(ni.if_index) + "/" + ni.ipv4_text + ";";
  return key;
}

// Returns the number of interfaces advertised on (-1: skipped because nothing changed or asleep).
int Readvertise(App& app, bool force) {
  if (app.suspended) return -1;  // nothing is advertised while asleep; resume re-advertises
  auto all = mar::net::EnumerateInterfaces();
  auto selected = mar::net::SelectInterfaces(all, app.cfg.bind_mode);
  const std::string key = InterfacesKey(selected, app.cfg.airplay_port);
  if (!force && key == app.advertised_key) return -1;  // address churn that does not affect us
  spdlog::info("Interfaces (bind mode '{}'):", mar::ToString(app.cfg.bind_mode));
  for (const auto& ni : all) {
    const bool used = std::any_of(selected.begin(), selected.end(),
                                  [&](const auto& s) { return s.if_index == ni.if_index; });
    spdlog::info("  {} if#{} {} [{}] {}{} - {}", used ? "*" : " ", ni.if_index, mar::WideToUtf8(ni.alias),
                 mar::net::ToString(ni.kind), ni.ipv4_text, ni.link_local ? " link-local" : "",
                 mar::WideToUtf8(ni.description));
  }
  app.advertiser->WithdrawAll();
  app.advertised_key = key;
  app.advertised_ifaces.clear();
  for (const auto& ni : selected) {
    const char* kind = ni.kind == mar::net::InterfaceKind::WiFi          ? "Wi-Fi"
                       : ni.kind == mar::net::InterfaceKind::Wired       ? "유선"
                       : ni.kind == mar::net::InterfaceKind::Thunderbolt ? "Thunderbolt"
                                                                          : "기타";
    app.advertised_ifaces.push_back({kind, ni.ipv4_text, mar::WideToUtf8(ni.description)});
  }
  if (!selected.empty()) app.advertiser->AdvertiseOn(app.cfg, selected);
  else spdlog::warn("No usable interface for bind mode '{}'. Check the network or change the bind mode (F1).",
                    mar::ToString(app.cfg.bind_mode));
  return static_cast<int>(selected.size());
}

bool StartServer(App& app, mar::Config& cfg) {
  mar::protocol::AirPlayServer::Callbacks cbs;
  cbs.on_connection_reset = [] {
    if (g_app && g_app->hwnd) PostMessageW(g_app->hwnd, WM_APP_RESTART_SERVER, 0, 0);
  };
  return app.server.Start(cfg, &app.video, &app.audio, &app.clock, std::move(cbs));
}

void PushOverlayConfig(App& app) { app.overlay.SetConfig(app.cfg, app.active_cfg); }

// Stops and restarts the AirPlay server on a worker thread (drops the current session). With
// start = false the server is only stopped (system going to sleep).
void RestartServerAsync(App& app, const char* why, bool start = true) {
  if (start && app.suspended) {
    spdlog::info("Server restart ({}) deferred: the system is going to sleep", why);
    return;  // the resume handler restarts the server
  }
  if (app.server_busy) {
    if (start) app.restart_pending = true;
    return;
  }
  if (app.server_worker.joinable()) app.server_worker.join();
  app.server_busy = true;
  spdlog::info("{} the AirPlay server ({})", start ? "Restarting" : "Stopping", why);
  mar::Config c = app.cfg;
  app.server_worker = std::thread([&app, c, start]() mutable {
    const ULONGLONG t0 = GetTickCount64();
    app.server.Stop();
    app.video.OnVideoStop();
    app.audio.OnAudioStop();
    app.clock.Reset();
    spdlog::info("AirPlay server stopped in {} ms", GetTickCount64() - t0);
    if (!start) {
      PostMessageW(app.hwnd, WM_APP_SERVER_STARTED, WM_SERVER_STOPPED_WP, 0);
      return;
    }
    const bool ok = StartServer(app, c);
    auto* result = new mar::Config(c);
    if (!PostMessageW(app.hwnd, WM_APP_SERVER_STARTED, ok ? 1 : 0, reinterpret_cast<LPARAM>(result))) delete result;
  });
}

void OnServerStarted(App& app, bool ok, std::unique_ptr<mar::Config> result) {
  app.server_busy = false;
  if (app.suspended) {  // a restart was already running when the sleep notice came: stop it again
    if (ok) {
      app.active_cfg = *result;
      RestartServerAsync(app, "system sleep", false);
    }
    return;
  }
  const bool after_resume = app.resume_restart;
  app.resume_restart = false;
  if (ok) {
    app.cfg.pk = result->pk;
    app.cfg.features = result->features;
    app.cfg.airplay_port = result->airplay_port;
    app.active_cfg = *result;
    app.auto_restart_failed = false;
    const int n = Readvertise(app, true);
    if (after_resume) {
      if (n > 0)
        spdlog::info("Power: resume complete - AirPlay server on TCP {}, mDNS advertising on {} interface(s) "
                     "(registration results follow as \"mDNS registered\")",
                     app.cfg.airplay_port, n);
      else
        spdlog::warn("Power: AirPlay server is back on TCP {}, but no network interface is up yet; it is advertised "
                     "as soon as the network returns",
                     app.cfg.airplay_port);
      app.resume_refresh_step = 0;
      SetTimer(app.hwnd, kResumeCheckTimer, kResumeRefreshMs[0], nullptr);
    }
  } else {
    app.auto_restart_failed = true;
    spdlog::error("AirPlay server did not {}. Quit other AirPlay receivers, then press \"지금 적용\" (F1).",
                  after_resume ? "restart after sleep" : "restart");
  }
  PushOverlayConfig(app);
  if (app.restart_pending) {
    app.restart_pending = false;
    RestartServerAsync(app, "queued request");
  }
}

void OnServerStopped(App& app) {
  app.server_busy = false;
  PushOverlayConfig(app);
  if (app.restart_pending && !app.suspended) {  // resumed while the stop was still running
    app.restart_pending = false;
    RestartServerAsync(app, "resume from sleep");
  }
}

// ---- Sleep / resume (lid close) ----------------------------------------------------------------

// PBT_APMSUSPEND: end the session cleanly before the network adapter powers down, so the Mac sees
// the receiver disappear instead of a half-open connection, and nothing is left bound or
// advertised on an interface that will come back with a new state.
void OnSuspend(App& app) {
  if (app.suspended && !app.resume_pending) return;  // duplicate notice
  app.suspended = true;
  app.resume_pending = false;
  app.suspend_ms = static_cast<std::int64_t>(GetTickCount64());
  spdlog::info("Power: system is going to sleep (lid closed / sleep). Ending the AirPlay session, withdrawing mDNS, "
               "stopping the server");
  KillTimer(app.hwnd, kDebounceTimer);
  KillTimer(app.hwnd, kRestartTimer);
  KillTimer(app.hwnd, kResumeTimer);
  KillTimer(app.hwnd, kResumeCheckTimer);
  app.restart_pending = false;
  app.gestures.Reset();
  ReleaseKeys(app, "system sleep");
  app.wifi.Set(false);
  app.advertiser->WithdrawAll();
  app.advertised_key.clear();
  app.advertised_ifaces.clear();
  RestartServerAsync(app, "system sleep", false);
  spdlog::default_logger()->flush();
}

// PBT_APMRESUMEAUTOMATIC (always) and PBT_APMRESUMESUSPEND (user present) both arrive after a
// resume; the first one schedules the restart, a later one only restarts the wait.
void OnResume(App& app, const char* kind) {
  if (!app.resume_pending) {
    const double slept = app.suspend_ms ? (GetTickCount64() - static_cast<ULONGLONG>(app.suspend_ms)) / 1000.0 : 0;
    spdlog::info("Power: resumed from sleep ({}, asleep ~{:.0f} s){}. Restarting the AirPlay server in {} ms once "
                 "the network adapter is back",
                 kind, slept, app.suspended ? "" : " without a suspend notice", kResumeDelayMs);
  }
  app.suspended = true;  // hold restarts / advertising until the delay has passed
  app.resume_pending = true;
  SetTimer(app.hwnd, kResumeTimer, kResumeDelayMs, nullptr);
}

// Resume, cfg.resume_relaunch: start a fresh copy of the app and quit this one. In-process
// recovery restarted the server, mDNS and the session cleanly, yet after a resume the Mac's video
// then arrived as 1-2 packets per 10 s with a delay growing to ~1 min, while a newly started
// process received the same Mac normally (logs 2026-12-08 16:30 and 17:00). A new process
// rebuilds every piece of state (UxPlay, Winsock, decoder, D3D11, WASAPI). The window position,
// size and fullscreen state are handed over on the command line; settings are in config.json.
bool RelaunchAfterResume(App& app) {
  wchar_t exe[MAX_PATH] = {};
  if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) return false;
  WINDOWPLACEMENT wp{sizeof(wp)};
  if (app.fullscreen) wp = app.placement;  // the windowed place to return to
  else GetWindowPlacement(app.hwnd, &wp);
  UINT show = wp.showCmd;
  if (show == SW_SHOWMINIMIZED || show == SW_MINIMIZE) show = SW_SHOWMINNOACTIVE;
  if (!IsWindowVisible(app.hwnd)) show = SW_HIDE;  // closed to the tray
  const RECT& r = wp.rcNormalPosition;
  wchar_t cmd[2 * MAX_PATH];
  std::swprintf(cmd, std::size(cmd), L"\"%s\" --after-resume --wait-pid %lu --placement %ld,%ld,%ld,%ld,%u%s", exe,
                GetCurrentProcessId(), r.left, r.top, r.right, r.bottom, show, app.fullscreen ? L" --fullscreen" : L"");
  STARTUPINFOW si{sizeof(si)};
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(exe, cmd, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
    spdlog::warn("Power: could not relaunch the app (error {}); restarting the server in this process instead",
                 GetLastError());
    return false;
  }
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  spdlog::info("Power: relaunching the app for a clean start after resume (new process {}); this one quits now",
               pi.dwProcessId);
  KillTimer(app.hwnd, kSaveTimer);
  mar::SaveConfig(app.cfg);
  spdlog::default_logger()->flush();
  DestroyWindow(app.hwnd);  // normal shutdown; the new process waits until this one has exited
  return true;
}

void OnResumeTimer(App& app) {
  KillTimer(app.hwnd, kResumeTimer);
  if (app.cfg.resume_relaunch && RelaunchAfterResume(app)) return;
  app.suspended = false;
  app.resume_pending = false;
  app.resume_restart = true;
  spdlog::info("Power: rescanning network interfaces and restarting the AirPlay server + mDNS");
  RestartServerAsync(app, "resume from sleep");  // OnServerStarted re-advertises on the fresh interface list
}

void SetTopmost(App& app, bool on) {
  SetWindowPos(app.hwnd, on ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

void RefreshAudioDevices(App& app) { app.overlay.SetAudioDevices(mar::audio::EnumerateOutputDevices()); }

void ScheduleSave(App& app) { SetTimer(app.hwnd, kSaveTimer, kSaveDelayMs, nullptr); }

// Physical resolution of the monitor showing the video window, clamped for AirPlay. Stored in
// cfg.detected_* (runtime only); with display_auto it becomes the advertised display size.
// keep_portrait (MVP 5): a portrait monitor is advertised portrait instead of turned landscape.
void DetectDisplay(mar::Config& cfg, HWND hwnd, bool keep_portrait) {
  const mar::DisplayMode m = mar::QueryWindowMonitorMode(hwnd);
  if (!m.ok()) {
    spdlog::warn("Could not read the monitor resolution; keeping {}x{}", cfg.display_width, cfg.display_height);
    return;
  }
  const mar::Size s = mar::ClampAirPlayResolution(m.width, m.height, keep_portrait);
  if (s.width != cfg.detected_width || s.height != cfg.detected_height)
    spdlog::info("Monitor {}: {}x{} @ {} Hz (physical pixels, orientation {}) -> AirPlay {}x{}{}{}",
                 mar::WideToUtf8(m.device), m.width, m.height, m.refresh, m.orientation * 90, s.width, s.height,
                 cfg.display_auto ? " (auto)" : " (manual preset in use)",
                 m.portrait() ? (keep_portrait ? ", portrait kept" : ", portrait turned landscape") : "");
  cfg.detected_width = s.width;
  cfg.detected_height = s.height;
}

// Advertise a portrait monitor as portrait: the setting, unless a Mac already ignored it this run.
bool KeepPortrait(const App& app, const mar::Config& cfg) { return cfg.auto_portrait && !app.portrait_fallback; }

// ---- Touch / pen control (MVP 4, docs/mvp4-touch-design.md) -----------------------------------

std::int64_t SteadyMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// While touch control is on, Windows' own tap / press-and-hold feedback (circles, the right-click
// square) would draw over the mirrored screen; contact visualization stays as touch feedback.
void SetTouchFeedback(HWND hwnd, bool control) {
  static const FEEDBACK_TYPE kTypes[] = {FEEDBACK_PEN_BARRELVISUALIZATION, FEEDBACK_PEN_TAP, FEEDBACK_PEN_DOUBLETAP,
                                         FEEDBACK_PEN_PRESSANDHOLD,        FEEDBACK_PEN_RIGHTTAP, FEEDBACK_TOUCH_TAP,
                                         FEEDBACK_TOUCH_DOUBLETAP,         FEEDBACK_TOUCH_PRESSANDHOLD,
                                         FEEDBACK_TOUCH_RIGHTTAP,          FEEDBACK_GESTURE_PRESSANDTAP};
  BOOL off = FALSE;
  for (FEEDBACK_TYPE t : kTypes)
    SetWindowFeedbackSetting(hwnd, t, 0, control ? sizeof(off) : 0, control ? &off : nullptr);
}

// The agent connection serves touch / pen and the keyboard (MVP 6): it runs while either is on.
bool InputChannelOn(const mar::Config& c) { return c.touch_control || c.keyboard_control; }

void ApplyTouchConfig(App& app, const mar::Config& c) {
  app.touch.Configure(InputChannelOn(c), static_cast<std::uint16_t>(c.touch_port), c.touch_token,
                      {c.touch_display_id, c.touch_display_name, c.device_name});
  SetTouchFeedback(app.hwnd, c.touch_control);
  if (!c.touch_control) app.gestures.Reset();
  if (InputChannelOn(c)) {
    app.touch.SetTarget(app.server.client_ip());
    SetTimer(app.hwnd, kTouchTimer, kTouchTickMs, nullptr);
  } else {
    KillTimer(app.hwnd, kTouchTimer);
    app.gestures.Reset();
  }
}

// Touch / pen go to the Mac only while the video is on screen: with the F1 panel open or the idle
// screen shown (no picture yet) they are left to Windows, which promotes them to mouse input for
// the panel and the idle screen buttons.
bool TouchActive(App& app) {
  return app.cfg.touch_control && !app.overlay.panel_visible() && !app.overlay.idle_screen_shown();
}

// WM_POINTERDOWN / UPDATE / UP for touch and pen while touch control is on. Returns true when the
// message was consumed (no mouse promotion, so the local cursor stays out of the way). Mouse
// pointers and everything while the settings panel is open keep the normal path.
bool HandlePointer(App& app, UINT msg, WPARAM wp) {
  if (!TouchActive(app)) return false;
  const UINT32 id = GET_POINTERID_WPARAM(wp);
  POINTER_INPUT_TYPE type = PT_POINTER;
  if (!GetPointerType(id, &type) || (type != PT_TOUCH && type != PT_PEN)) return false;
  POINTER_INFO info{};
  bool barrel = false;
  if (type == PT_PEN) {
    POINTER_PEN_INFO pen{};
    if (!GetPointerPenInfo(id, &pen)) return false;
    info = pen.pointerInfo;
    barrel = (pen.penFlags & PEN_FLAG_BARREL) != 0;
  } else {
    POINTER_TOUCH_INFO t{};
    if (!GetPointerTouchInfo(id, &t)) return false;
    info = t.pointerInfo;
  }
  const auto v = app.video.stats();
  if (!v.streaming || v.width <= 0 || v.height <= 0) {
    app.gestures.Reset();
    return false;  // nothing mirrored: normal Windows behaviour
  }
  RECT rc{};
  GetClientRect(app.hwnd, &rc);
  POINT pt = info.ptPixelLocation;
  ScreenToClient(app.hwnd, &pt);
  // MVP 5: the notice bar over the video takes the contacts that start on it (and pen hover over
  // it); Windows promotes them to mouse input for its buttons.
  if (app.notice_touch && id == app.notice_pointer) {
    if (msg == WM_POINTERUP || (info.pointerFlags & POINTER_FLAG_CANCELED)) app.notice_touch = false;
    return false;
  }
  if (!app.gestures.busy() && app.overlay.NoticeContains(pt.x, pt.y)) {
    if (msg == WM_POINTERDOWN) {
      app.notice_touch = true;
      app.notice_pointer = id;
    }
    return false;
  }
  // Picture on screen (rotated by the receiver, MVP 5), then the Mac screen inside the frame (bars
  // macOS adds when the aspect ratios differ). See input::MapClientToMac.
  const auto ts = app.touch.status();
  const mar::input::MacPoint mp = mar::input::MapClientToMac(rc.right, rc.bottom, v.width, v.height, v.rotation,
                                                             ts.display_w, ts.display_h, pt.x, pt.y);
  if (!mp.valid) return true;
  app.gestures.SetPixelSize(mp.px_w, mp.px_h);

  using PE = mar::input::PointerEvent;
  PE e;
  e.id = id;
  e.kind = type == PT_PEN ? PE::Kind::Pen : PE::Kind::Touch;
  e.in_contact = (info.pointerFlags & POINTER_FLAG_INCONTACT) != 0;
  e.barrel = barrel;
  e.t_ms = SteadyMs();
  e.phase = msg == WM_POINTERDOWN ? PE::Phase::Down : msg == WM_POINTERUP ? PE::Phase::Up : PE::Phase::Update;
  if (info.pointerFlags & POINTER_FLAG_CANCELED) e.phase = PE::Phase::Cancel;
  e.x = mp.x;
  e.y = mp.y;
  const bool inside = mp.inside;
  // Contacts must start on the picture (the black bars do nothing); a drag may leave it (clamped).
  if (e.phase == PE::Phase::Down && !inside) return true;
  if (e.kind == PE::Kind::Pen && e.phase == PE::Phase::Update && !inside && !app.gestures.busy()) return true;
  app.gestures.OnPointer(e);
  return true;
}

std::string TouchStatusText(const mar::input::TouchSender::Status& s, int port) {
  using St = mar::input::TouchSender::State;
  char buf[512];
  switch (s.state) {
    case St::Off: return "꺼짐";
    case St::NoSession: return "미러링 연결 대기 중 (송신 Mac 주소 없음)";
    case St::NoCode: return "페어링 코드를 입력하세요 (F1 > 입력 제어)";
    case St::Waiting:
      std::snprintf(buf, sizeof(buf),
                    "에이전트 응답 없음 (%s, UDP %d) - MacTouchAgent 2.0 업데이트가 필요하거나 페어링 코드가 다릅니다",
                    s.target.c_str(), port);
      return buf;
    case St::Connected:
      if (s.agent_paused) {
        std::snprintf(buf, sizeof(buf), "Mac에서 일시정지됨 · %.0f ms · %s - 메뉴 막대 MacTouchAgent에서 재개",
                      s.rtt_ms, s.target.c_str());
        return buf;
      }
      std::snprintf(buf, sizeof(buf), "연결됨 · %.0f ms · %s · 대상 화면 %dx%d pt%s", s.rtt_ms, s.target.c_str(),
                    s.display_w, s.display_h,
                    !s.target_supported   ? " - 에이전트가 구버전이라 대상 화면 선택이 적용되지 않음"
                    : s.selection_missing ? " - 선택한 화면이 연결돼 있지 않아 자동으로 대체"
                                          : "");
      return buf;
  }
  return {};
}

// ---- Keyboard forwarding (MVP 6, docs/mvp6-keyboard-design.md) ---------------------------------

bool HandleKey(App& app, WPARAM key, LPARAM lp);
void ToggleKeyboard(App& app);

mar::input::KeyMapOptions KeyOptions(const mar::Config& c) {
  mar::input::KeyMapOptions o;
  o.swap_ctrl_cmd = c.keyboard_swap_ctrl_cmd;
  o.hangul = mar::input::HangulModeFromString(c.keyboard_hangul);
  o.right_alt_hangul = c.keyboard_right_alt_hangul;
  return o;
}

// Why keys are not forwarded right now (nullptr = they are). Section 2.3.
const char* KeyboardBlocker(App& app) {
  if (!app.cfg.keyboard_control) return "꺼짐";
  const auto ts = app.touch.status();
  using St = mar::input::TouchSender::State;
  if (ts.state == St::NoCode) return "페어링 코드를 입력하세요 (F1 > 입력 제어)";
  if (ts.state != St::Connected) return "Mac 에이전트 연결 대기 (미러링 연결 후 자동)";
  if (!ts.keyboard_supported) return "Mac의 MacTouchAgent가 키보드를 지원하지 않음 - 1.4 이상으로 업데이트하세요";
  if (ts.agent_paused) return "Mac에서 일시정지됨 (메뉴 막대 MacTouchAgent에서 재개)";
  if (!app.video.stats().streaming || app.overlay.idle_screen_shown()) return "미러링 화면이 나오면 전달합니다";
  if (app.overlay.panel_visible()) return "준비됨 · 설정 창(F1)을 닫으면 전달합니다";
  if (GetFocus() != app.hwnd) return "준비됨 · 영상 창을 클릭하면 전달합니다";
  return nullptr;
}

std::string KeyboardStatusText(App& app, bool& ok) {
  const char* blocker = KeyboardBlocker(app);
  const char* hangul = "Control+Space";
  switch (mar::input::HangulModeFromString(app.cfg.keyboard_hangul)) {
    case mar::input::HangulMode::CapsLock: hangul = "CapsLock"; break;
    case mar::input::HangulMode::MacSwitch: hangul = "Mac 직접 전환"; break;
    case mar::input::HangulMode::CmdSpace: hangul = "Command+Space"; break;
    case mar::input::HangulMode::OptionSpace: hangul = "Option+Space"; break;
    case mar::input::HangulMode::ShiftSpace: hangul = "Shift+Space"; break;
    case mar::input::HangulMode::RightCommand: hangul = "오른쪽 Command"; break;
    default: break;
  }
  const std::string detail =
      std::string(app.cfg.keyboard_swap_ctrl_cmd ? "Ctrl=Command" : "Ctrl=Control") + " · 한/영=" + hangul;
  ok = blocker == nullptr || std::string_view(blocker).rfind("준비됨", 0) == 0;
  if (!blocker) return "Mac으로 전달 중 · " + detail + " · Ctrl+Alt+K로 끄기";
  return blocker;
}

void SendKeyMessages(App& app, const std::vector<mar::input::KeyMessage>& msgs) {
  for (const auto& m : msgs) app.touch.SendKey(m);
}

// Lets go of every key held on the Mac (focus lost, F1, toggle off, pause, session end, sleep).
void ReleaseKeys(App& app, const char* reason) {
  const auto msgs = app.keys.ReleaseAll();
  if (msgs.empty()) return;
  spdlog::info("Keyboard: released all keys ({})", reason);
  SendKeyMessages(app, msgs);
}

// Checks the forwarding conditions; releases held keys and gives the IME back when they no longer
// hold. Called on every forwarded key, every stats tick and after state changes.
bool UpdateKeyboardMode(App& app) {
  const char* blocker = KeyboardBlocker(app);
  const bool active = blocker == nullptr;
  if (!active) {
    ReleaseKeys(app, blocker);
    if (app.ime_detached) {
      ImmAssociateContextEx(app.hwnd, nullptr, IACE_DEFAULT);
      app.ime_detached = false;
    }
  }
  if (active != app.keys_forwarding) {
    app.keys_forwarding = active;
    if (active) spdlog::info("Keyboard: forwarding keys to the Mac");
    else if (app.cfg.keyboard_control) spdlog::info("Keyboard: not forwarding ({})", blocker);
  }
  return active;
}

// Key, character and IME messages of the video window while forwarding is active: reserved keys
// (F1, F11, Ctrl+Alt+K) stay with this app, everything else goes to the Mac by physical scan code
// and nothing reaches DefWindowProc (no Alt menu mode, no Alt+F4, no IME composition).
bool HandleKeyboardMessage(App& app, HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  const bool key = msg == WM_KEYDOWN || msg == WM_KEYUP || msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP;
  const bool text = msg == WM_CHAR || msg == WM_SYSCHAR || msg == WM_DEADCHAR || msg == WM_SYSDEADCHAR ||
                    msg == WM_IME_STARTCOMPOSITION || msg == WM_IME_COMPOSITION || msg == WM_IME_ENDCOMPOSITION ||
                    msg == WM_IME_CHAR || msg == WM_IME_KEYDOWN || msg == WM_IME_KEYUP;
  if ((!key && !text) || !app.cfg.keyboard_control || hwnd != app.hwnd) return false;
  if (!UpdateKeyboardMode(app)) return false;
  if (!app.ime_detached) {
    ImmAssociateContextEx(hwnd, nullptr, 0);  // no Windows IME: the Mac composes Hangul
    app.ime_detached = true;
  }
  if (text) return true;

  const bool down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
  const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
  const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
  if (wp == VK_F1 || wp == VK_F11 || (wp == 'K' && ctrl && alt)) {
    if (down) HandleKey(app, wp, lp);  // may stop forwarding (F1, Ctrl+Alt+K): keys are released there
    return true;
  }

  mar::input::KeyInput in;
  in.vk = static_cast<std::uint32_t>(wp);
  in.scan = static_cast<std::uint16_t>((lp >> 16) & 0xFF);
  in.extended = (lp & (1 << 24)) != 0;
  in.down = down;
  in.repeat = down && (lp & (1 << 30)) != 0;
  in.time_ms = static_cast<std::uint32_t>(GetMessageTime());
  if (in.scan == 0) {  // synthesized input (touch keyboard, SendInput with a VK only)
    const UINT sc = MapVirtualKeyW(static_cast<UINT>(wp), MAPVK_VK_TO_VSC_EX);
    in.scan = static_cast<std::uint16_t>(sc & 0xFF);
    in.extended = (sc & 0xFF00) == 0xE000;
  }
  const auto opt = KeyOptions(app.cfg);
  auto msgs = app.keys.OnKey(in, opt);
  if (app.hangul_logs < 20 && mar::input::KeyboardState::IsHangulKey(in, opt)) {
    ++app.hangul_logs;
    const char* name = msg == WM_KEYDOWN ? "WM_KEYDOWN" : msg == WM_KEYUP ? "WM_KEYUP"
                       : msg == WM_SYSKEYDOWN ? "WM_SYSKEYDOWN" : "WM_SYSKEYUP";
    std::string sent;
    for (const auto& m : msgs) {
      if (!sent.empty()) sent += ' ';
      if (m.flags & mar::input::kKeyInputSource) sent += "input-source";
      else sent += fmt::format("{:02X}{}", m.key, (m.flags & mar::input::kKeyDown) ? "v" : "^");
    }
    spdlog::info("Keyboard: 한/영 {} VK 0x{:02X} scan 0x{:02X}{}{} t={} -> {} [{}]", name, in.vk, in.scan,
                 in.extended ? " ext" : "", in.repeat ? " repeat" : "", in.time_ms,
                 mar::input::ToString(opt.hangul), sent.empty() ? "nothing sent" : sent);
  }
  SendKeyMessages(app, msgs);
  return true;
}

// Applies an edited configuration: runtime settings take effect at once, server settings (display
// size / FPS / HEVC / name) are applied by a server restart, right away when nobody is connected,
// otherwise when the current session ends (or "지금 적용").
void ApplyConfig(App& app, mar::Config next) {
  mar::Config& cur = app.cfg;
  // Identity and values owned by the protocol layer are never edited by the UI.
  next.pk = cur.pk;
  next.features = cur.features;
  next.airplay_port = cur.airplay_port;
  next.device_id = cur.device_id;
  if (next.detected_width == 0) {
    next.detected_width = cur.detected_width;
    next.detected_height = cur.detected_height;
  }
  if (next.auto_portrait != cur.auto_portrait) {  // MVP 5: detect again with the new rule
    app.portrait_fallback = false;
    spdlog::info("Portrait auto-detection {}", next.auto_portrait ? "on" : "off");
    DetectDisplay(next, app.hwnd, KeepPortrait(app, next));
  }
  mar::ApplyAutoDisplay(next);
  if (next.video_rotation != cur.video_rotation || next.rotate_to_fill != cur.rotate_to_fill) {
    app.video.SetRotation(next.video_rotation, next.rotate_to_fill);
    spdlog::info("Picture rotation set to {} deg, rotate to fill {}", next.video_rotation,
                 next.rotate_to_fill ? "on" : "off");
  }
  next.pi = cur.pi;

  if (next.hw_decode != cur.hw_decode) app.video.RequestHwDecode(next.hw_decode);
  if (next.vsync != cur.vsync) app.video.SetVsync(next.vsync);
  if (next.late_drop_ms != cur.late_drop_ms) app.video.SetLateDropMs(next.late_drop_ms);
  if (next.av_latency_ms != cur.av_latency_ms) {
    app.video.SetLatencyMs(next.av_latency_ms);
    app.audio.SetLatencyMs(next.av_latency_ms);
  }
  if (next.audio_offset_ms != cur.audio_offset_ms) app.audio.SetOffsetMs(next.audio_offset_ms);
  if (next.audio_device_id != cur.audio_device_id) app.audio.SetOutputDevice(next.audio_device_id);
  if (next.audio_muted != cur.audio_muted) {
    app.audio.SetMuted(next.audio_muted);
    spdlog::info("Audio {}", next.audio_muted ? "muted" : "unmuted");
  }
  if (next.block_new_connections != cur.block_new_connections) {
    app.server.SetBlockNewConnections(next.block_new_connections);
    spdlog::info("New connections {}", next.block_new_connections ? "blocked" : "allowed");
  }
  if (next.always_on_top != cur.always_on_top) SetTopmost(app, next.always_on_top);
  if (next.show_hud != cur.show_hud) app.overlay.SetHudVisible(next.show_hud);
  if (next.idle_screen != cur.idle_screen) app.overlay.SetIdleScreenEnabled(next.idle_screen);
  const bool touch_changed = next.touch_control != cur.touch_control || next.touch_port != cur.touch_port ||
                             next.touch_token != cur.touch_token || next.touch_display_id != cur.touch_display_id ||
                             next.touch_display_name != cur.touch_display_name || next.device_name != cur.device_name ||
                             next.keyboard_control != cur.keyboard_control;
  // Keyboard off, or another pairing / port: let go of everything on the Mac first.
  if (!next.keyboard_control || next.touch_port != cur.touch_port || next.touch_token != cur.touch_token)
    ReleaseKeys(app, "keyboard settings changed");
  if (touch_changed) {
    ApplyTouchConfig(app, next);
    if (next.touch_control != cur.touch_control) spdlog::info("Touch control {}", next.touch_control ? "on" : "off");
  }
  if (next.keyboard_control != cur.keyboard_control || next.keyboard_swap_ctrl_cmd != cur.keyboard_swap_ctrl_cmd ||
      next.keyboard_hangul != cur.keyboard_hangul || next.keyboard_right_alt_hangul != cur.keyboard_right_alt_hangul)
    spdlog::info("Keyboard forwarding {} (Ctrl -> {}, 한/영 {}, right Alt {})", next.keyboard_control ? "on" : "off",
                 next.keyboard_swap_ctrl_cmd ? "Command" : "Control", next.keyboard_hangul,
                 next.keyboard_right_alt_hangul ? "= 한/영" : "= right Option");
  const bool rebind = next.bind_mode != cur.bind_mode;
  const bool restart_fields_changed = NeedsServerRestart(next, cur);

  cur = next;
  ScheduleSave(app);
  UpdateKeyboardMode(app);  // forwarding switched off: IME back, title updated on the next tick
  if (rebind) Readvertise(app, true);
  if (restart_fields_changed) {
    app.auto_restart_failed = false;
    if (NeedsServerRestart(cur, app.active_cfg) && app.server.open_connections.load() == 0)
      RestartServerAsync(app, "settings changed, no active session");
    else if (NeedsServerRestart(cur, app.active_cfg))
      spdlog::info("Display/name settings changed; they apply when the current session ends");
  }
  PushOverlayConfig(app);
}

void ToggleFullscreen(App& app) {
  HWND h = app.hwnd;
  if (!app.fullscreen) {
    GetWindowPlacement(h, &app.placement);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi);
    SetWindowLongPtrW(h, GWL_STYLE, WS_POPUP | WS_VISIBLE);
    SetWindowPos(h, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                 mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
  } else {
    SetWindowLongPtrW(h, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
    SetWindowPlacement(h, &app.placement);
    SetWindowPos(h, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
  }
  app.fullscreen = !app.fullscreen;
}

void ShowMainWindow(App& app) {
  ShowWindow(app.hwnd, IsIconic(app.hwnd) ? SW_RESTORE : SW_SHOW);
  SetForegroundWindow(app.hwnd);
}

void OpenSettings(App& app) {
  ShowMainWindow(app);
  RefreshAudioDevices(app);
  PushOverlayConfig(app);
  app.gestures.Reset();  // touches go to the panel from now on
  ReleaseKeys(app, "settings panel opened");
  // Touch / keyboard control on but no code yet: open straight on the pairing code boxes.
  if (InputChannelOn(app.cfg) && mar::input::NormalizePairingCode(app.cfg.touch_token).empty())
    app.overlay.ShowPairingCode();
  app.overlay.SetPanelVisible(true);
}

// ---- System tray ------------------------------------------------------------------------------

void UpdateTray(App& app, bool streaming) {
  std::wstring tip = mar::Utf8ToWide(app.cfg.device_name) + (streaming ? L"\n미러링 중" : L"\n연결 대기 중");
  if (app.cfg.block_new_connections) tip += L" · 새 연결 차단";
  if (app.tray_added && tip == app.tray_tip) return;
  NOTIFYICONDATAW nid{sizeof(nid)};
  nid.hWnd = app.hwnd;
  nid.uID = kTrayId;
  nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
  nid.uCallbackMessage = WM_APP_TRAY;
  nid.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
  wcsncpy_s(nid.szTip, tip.c_str(), _TRUNCATE);
  if (!app.tray_added) {
    app.tray_added = Shell_NotifyIconW(NIM_ADD, &nid) != FALSE;
    if (app.tray_added) {
      nid.uVersion = NOTIFYICON_VERSION_4;
      Shell_NotifyIconW(NIM_SETVERSION, &nid);
    }
  } else {
    Shell_NotifyIconW(NIM_MODIFY, &nid);
  }
  app.tray_tip = tip;
}

void RemoveTray(App& app) {
  if (!app.tray_added) return;
  NOTIFYICONDATAW nid{sizeof(nid)};
  nid.hWnd = app.hwnd;
  nid.uID = kTrayId;
  Shell_NotifyIconW(NIM_DELETE, &nid);
  app.tray_added = false;
}

void ShowTrayMenu(App& app) {
  HMENU m = CreatePopupMenu();
  const bool visible = IsWindowVisible(app.hwnd) && !IsIconic(app.hwnd);
  AppendMenuW(m, MF_STRING, kCmdShow, visible ? L"창 숨기기" : L"창 표시");
  AppendMenuW(m, MF_STRING, kCmdSettings, L"설정 열기\tF1");
  AppendMenuW(m, MF_STRING | (app.cfg.show_hud ? MF_CHECKED : 0), kCmdHud, L"통계 HUD\tF3");
  AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(m, MF_STRING, kCmdDisconnect, L"연결 끊기");
  AppendMenuW(m, MF_STRING | (app.cfg.block_new_connections ? MF_CHECKED : 0), kCmdBlock, L"새 연결 차단");
  AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(m, MF_STRING, kCmdExit, L"종료");
  POINT pt{};
  GetCursorPos(&pt);
  SetForegroundWindow(app.hwnd);  // required so the menu closes when clicking elsewhere
  const UINT cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, pt.x, pt.y, 0, app.hwnd, nullptr);
  PostMessageW(app.hwnd, WM_NULL, 0, 0);
  DestroyMenu(m);
  mar::Config next = app.cfg;
  switch (cmd) {
    case kCmdShow:
      if (visible) ShowWindow(app.hwnd, SW_HIDE);
      else ShowMainWindow(app);
      break;
    case kCmdSettings: OpenSettings(app); break;
    case kCmdHud:
      next.show_hud = !next.show_hud;
      ApplyConfig(app, next);
      break;
    case kCmdDisconnect: RestartServerAsync(app, "disconnect requested"); break;
    case kCmdBlock:
      next.block_new_connections = !next.block_new_connections;
      ApplyConfig(app, next);
      break;
    case kCmdExit: DestroyWindow(app.hwnd); break;
  }
}

// ---- Portrait rotation (MVP 5, docs/mvp5-portrait-design.md) -----------------------------------

// Notice bar over the video, once per stats tick:
// - Orientation: the 2-in-1 was turned during a session, so the advertised orientation no longer
//   matches the monitor. "세로로/가로로 다시 연결" restarts the server; otherwise the new size applies
//   when the session ends (the usual deferred restart).
// - Fallback: a Mac keeps sending a landscape picture for a portrait size. From then on this run
//   advertises landscape (portrait_fallback) and says so for 20 s.
void UpdatePortraitNotice(App& app, const mar::video::VideoStats& v, mar::ui::HudInfo& h, std::int64_t now) {
  const mar::Config& act = app.active_cfg;
  const mar::Config& cur = app.cfg;
  const bool session = app.server.open_connections.load() > 0;
  const bool adv_portrait = act.display_height > act.display_width;

  const bool mac = mar::protocol::AirPlayServer::IsMacModel(app.server.client_model());
  if (session && v.picture && act.display_auto && adv_portrait && v.width > v.height && mac) {
    if (++app.landscape_ticks >= 3 && !app.portrait_fallback) {
      app.portrait_fallback = true;
      spdlog::warn("The Mac ({}) sends {}x{} for the advertised portrait {}x{}: advertising landscape from the next "
                   "connection",
                   app.server.client_model(), v.width, v.height, act.display_width, act.display_height);
      mar::Config next = app.cfg;
      DetectDisplay(next, app.hwnd, KeepPortrait(app, next));
      ApplyConfig(app, next);
      app.fallback_notice_until_ns = now + 20'000'000'000LL;
    }
  } else {
    app.landscape_ticks = 0;
  }

  app.notice = App::Notice::None;
  const bool want_portrait = cur.display_height > cur.display_width;
  const std::string key = std::to_string(cur.display_width) + "x" + std::to_string(cur.display_height);
  if (session && cur.display_auto && act.display_auto && want_portrait != adv_portrait && !app.portrait_fallback &&
      app.notice_dismissed != key) {
    app.notice = App::Notice::Orientation;
    h.notice = want_portrait ? "화면이 세로로 바뀌었습니다. 다시 연결하면 Mac이 세로 디스플레이(" + key + ")로 인식합니다."
                             : "화면이 가로로 바뀌었습니다. 다시 연결하면 Mac이 가로 디스플레이(" + key + ")로 인식합니다.";
    h.notice += "\n연결이 잠깐 끊기며, Mac에서 다시 선택해야 할 수 있습니다. 그냥 두면 이번 연결이 끝난 뒤 적용됩니다.";
    h.notice_button = want_portrait ? "세로로 다시 연결" : "가로로 다시 연결";
  } else if (app.fallback_notice_until_ns > now) {
    app.notice = App::Notice::Fallback;
    h.notice = "Mac이 세로 화면을 쓰지 않아 가로 영상이 오고 있습니다. 다음 연결부터 가로 해상도로 알립니다.\n"
               "다시 세로로 시도하려면 F1 > 영상 > 세로 회전 자동 대응을 껐다 켜세요.";
    h.notice_warn = true;
  }
}

void OnNoticeAction(App& app, bool dismiss) {
  if (app.notice == App::Notice::Orientation) {
    if (dismiss) {
      app.notice_dismissed = std::to_string(app.cfg.display_width) + "x" + std::to_string(app.cfg.display_height);
      spdlog::info("Orientation notice put off; {} applies when the session ends", app.notice_dismissed);
    } else {
      app.auto_restart_failed = false;
      RestartServerAsync(app, "display orientation changed, reconnect requested");
    }
  } else if (app.notice == App::Notice::Fallback) {
    app.fallback_notice_until_ns = 0;
  }
  app.notice = App::Notice::None;
}

// ---- Status -----------------------------------------------------------------------------------

void UpdateStats(App& app) {
  const auto v = app.video.stats();
  const auto a = app.audio.stats();
  const std::int64_t now = mar::sync::MediaClock::NowNs();
  const double secs = app.last_stats_ns ? (now - app.last_stats_ns) / 1e9 : 1.0;
  const double fps = secs > 0 ? static_cast<double>(v.presented - app.last_presented) / secs : 0;
  app.last_presented = v.presented;
  app.last_stats_ns = now;

  std::string title = app.cfg.device_name;
  if (v.streaming) {
    char buf[256];
    std::snprintf(buf, sizeof(buf), " | %dx%d %s %s/%s | %.0f fps | late drop %llu forced %llu", v.width, v.height,
                  v.h265 ? "HEVC" : "H.264", v.hw_active ? "HW" : "SW", v.vp_path ? "VP" : "shader", fps,
                  static_cast<unsigned long long>(v.dropped_late), static_cast<unsigned long long>(v.forced_presents));
    title += buf;
    if (a.codec_ct) {
      std::snprintf(buf, sizeof(buf), " | audio sync %+.1f ms", a.last_sync_error_ms);
      title += buf;
    }
  } else {
    title += " | 연결 대기 중 (TCP " + std::to_string(app.cfg.airplay_port) + ")";
  }
  if (app.cfg.audio_muted) title += " | 음소거";
  if (app.cfg.keyboard_control && UpdateKeyboardMode(app))
    title += "   [키보드 → Mac · Ctrl+Alt+K 끄기 · F1 설정 · F11 전체화면]";
  else
    title += "   [F1 설정 · F3 HUD · F11 전체화면 · F2 로그]";
  SetWindowTextW(app.hwnd, mar::Utf8ToWide(title).c_str());

  mar::ui::HudInfo h;
  h.streaming = v.streaming;
  h.width = v.width;
  h.height = v.height;
  h.h265 = v.h265;
  h.hw = v.hw_active;
  h.vp = v.vp_path;
  h.rotation = v.rotation;
  h.vp_rotation = v.vp_rotation;
  h.fps = fps;
  h.late_drop = v.dropped_late;
  h.forced = v.forced_presents;
  h.video_offset_ms = v.video_adj_ms;
  h.audio_active = a.codec_ct != 0;
  h.audio_sync_ms = a.last_sync_error_ms;
  h.audio_device = a.device_name;
  h.audio_default = a.following_default;
  h.muted = app.cfg.audio_muted;
  h.port = app.cfg.airplay_port;
  h.blocking = app.cfg.block_new_connections;
  h.advertised = (app.active_cfg.display_auto ? "자동 " : "") + std::to_string(app.active_cfg.display_width) + "x" +
                 std::to_string(app.active_cfg.display_height) + " @" + std::to_string(app.active_cfg.max_fps) + "fps";
  if (app.cfg.keyboard_control) {
    UpdateKeyboardMode(app);  // session ended, paused, agent gone: release held keys
    h.keyboard_enabled = true;
    h.keyboard_status = KeyboardStatusText(app, h.keyboard_ok);
    h.keyboard_forwarding = app.keys_forwarding;
  }
  if (InputChannelOn(app.cfg)) {
    const auto ts = app.touch.status();
    h.touch_enabled = true;
    h.touch_connected = ts.state == mar::input::TouchSender::State::Connected;
    h.touch_status = TouchStatusText(ts, app.cfg.touch_port);
    h.touch_paused = ts.agent_paused;
    h.touch_list_version = ts.list_version;
    h.touch_selection_missing = ts.selection_missing;
    h.touch_auto_display = mar::input::AutoDisplay(ts.displays, app.cfg.device_name);
    for (const auto& d : ts.displays) {
      std::string tags;
      if (d.builtin) tags += " · 내장";
      if (d.main) tags += " · 메인";
      if (d.mirrors) tags += " · 미러링";
      char size[96];
      std::snprintf(size, sizeof(size), " — %dx%d pt (%dx%d px)", d.w, d.h, d.pw, d.ph);
      h.touch_displays.push_back({d.id, d.name, (d.name.empty() ? "디스플레이 " + std::to_string(d.id) : d.name) + size + tags});
    }
  }
  // Idle screen.
  h.picture = v.picture;
  h.device_name = app.active_cfg.device_name.empty() ? app.cfg.device_name : app.active_cfg.device_name;
  h.adv_auto = app.active_cfg.display_auto;
  h.adv_width = app.active_cfg.display_width;
  h.adv_height = app.active_cfg.display_height;
  h.adv_fps = app.active_cfg.max_fps;
  h.adv_h265 = app.active_cfg.h265;
  h.interfaces = app.advertised_ifaces;
  h.server_failed = app.auto_restart_failed;
  h.server_restarting = app.server_busy;
  h.suspended = app.suspended || app.resume_pending;
  h.connecting = !v.picture && app.server.open_connections.load() > 0;
  if (h.connecting) h.client_ip = app.server.client_ip();
  UpdatePortraitNotice(app, v, h, now);
  app.overlay.SetHud(h);
  UpdateTray(app, v.streaming);

  // Wi-Fi media streaming mode only while a sender is connected (never while asleep).
  app.wifi.Set(app.cfg.wifi_streaming_mode && !app.suspended && app.server.open_connections.load() > 0);

  // Pending display/name settings: apply once the receiver has been idle for 2 s.
  if (v.streaming || app.server.open_connections.load() > 0) {
    app.idle_since_ns = 0;
  } else {
    if (app.idle_since_ns == 0) app.idle_since_ns = now;
    if (now - app.idle_since_ns > 2'000'000'000LL && !app.server_busy && !app.suspended && !app.auto_restart_failed &&
        NeedsServerRestart(app.cfg, app.active_cfg))
      RestartServerAsync(app, "applying display/name settings while idle");
  }
}

// Ctrl+Alt+K / F1 > 입력 제어 checkbox. Turning it off releases held keys (ApplyConfig).
void ToggleKeyboard(App& app) {
  mar::Config next = app.cfg;
  next.keyboard_control = !next.keyboard_control;
  spdlog::info("Ctrl+Alt+K: keyboard forwarding {}", next.keyboard_control ? "on" : "off");
  ApplyConfig(app, next);
  UpdateStats(app);  // title / HUD at once
}

// Returns true if the key was handled. lp bit 30 = auto-repeat (toggles ignore repeats).
bool HandleKey(App& app, WPARAM key, LPARAM lp) {
  const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
  const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
  const bool repeat = (lp & (1 << 30)) != 0;
  mar::Config next = app.cfg;
  switch (key) {
    case 'K':  // Ctrl+Alt+K: keyboard forwarding on / off (MVP 6), also while forwarding
      if (!ctrl || !alt) return false;
      if (!repeat) ToggleKeyboard(app);
      return true;
    case VK_F1:
      if (!repeat) {
        if (app.overlay.panel_visible()) app.overlay.SetPanelVisible(false);
        else OpenSettings(app);
      }
      return true;
    case VK_F2:
      if (!repeat) ShowWindow(app.log_wnd, IsWindowVisible(app.log_wnd) ? SW_HIDE : SW_SHOWNOACTIVATE);
      return true;
    case VK_F3:
      if (!repeat) {
        next.show_hud = !next.show_hud;
        ApplyConfig(app, next);
      }
      return true;
    case VK_F5:
      if (!repeat) {
        spdlog::info("F5: re-advertising");
        Readvertise(app, true);
      }
      return true;
    case VK_F11:
      if (!repeat) ToggleFullscreen(app);
      return true;
    case VK_ESCAPE:
      if (app.fullscreen) ToggleFullscreen(app);
      else if (app.overlay.panel_visible()) app.overlay.SetPanelVisible(false);
      return true;
    case 'M':
      if (ctrl || alt) return false;
      if (!repeat) {
        next.audio_muted = !next.audio_muted;
        ApplyConfig(app, next);
      }
      return true;
    case 'H':
      if (!ctrl) return false;
      if (!repeat) {
        next.hw_decode = !next.hw_decode;
        ApplyConfig(app, next);
      }
      return true;
    case 'T':
      if (!ctrl) return false;
      if (!repeat) {
        next.always_on_top = !next.always_on_top;
        ApplyConfig(app, next);
        spdlog::info("Always on top {}", next.always_on_top ? "on" : "off");
      }
      return true;
  }
  return false;
}

void HandleUiAction(App& app, const mar::ui::UiAction& a) {
  using K = mar::ui::UiAction::Kind;
  switch (a.kind) {
    case K::ConfigChanged: ApplyConfig(app, a.cfg); break;
    // F1 > 터치 / 펜 "페어링": code saved (and touch control switched on) by ApplyConfig, then a Ping at
    // once and a quick status refresh so the panel shows "연결됨 · N ms" without closing F1.
    case K::PairTouch:
      spdlog::info("Touch: pairing requested from the settings panel");
      ApplyConfig(app, a.cfg);
      app.touch.SetTarget(app.server.client_ip());
      app.touch.PingNow();
      app.pair_ticks = kPairTicks;
      SetTimer(app.hwnd, kPairTimer, kPairTickMs, nullptr);
      UpdateStats(app);
      break;
    case K::Disconnect: RestartServerAsync(app, "disconnect requested"); break;
    case K::ApplyRestart:
      app.auto_restart_failed = false;
      RestartServerAsync(app, "apply display/name settings now");
      break;
    case K::Readvertise: Readvertise(app, true); break;
    case K::OpenLogFolder:
      ShellExecuteW(nullptr, L"open", mar::LogDirectory().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
      break;
    // Idle screen buttons: exactly what the shortcut keys do (lp 0 = not an auto-repeat).
    case K::OpenSettings: HandleKey(app, VK_F1, 0); break;
    case K::ToggleHud: HandleKey(app, VK_F3, 0); break;
    case K::ToggleLog: HandleKey(app, VK_F2, 0); break;
    case K::NoticeAction: OnNoticeAction(app, false); break;
    case K::NoticeDismiss: OnNoticeAction(app, true); break;
  }
  if (a.kind == K::NoticeAction || a.kind == K::NoticeDismiss) UpdateStats(app);  // hide the bar at once
}

// WM_DISPLAYCHANGE, after kDisplayDebounceMs without another one (MVP 5): a 2-in-1 tilted for a
// moment while being picked up settles back without any effect. Re-detects the monitor (auto
// resolution follows, portrait kept with auto_portrait) and refits a full-screen window.
void OnDisplaySettled(App& app) {
  const mar::DisplayMode m = mar::QueryWindowMonitorMode(app.hwnd);
  if (m.ok() && m.portrait() != app.monitor_portrait) {
    app.monitor_portrait = m.portrait();
    spdlog::info("Monitor turned {} ({}x{}, orientation {} deg)", m.portrait() ? "portrait" : "landscape", m.width,
                 m.height, m.orientation * 90);
    app.portrait_fallback = false;  // a new orientation gets a new try
    app.notice_dismissed.clear();
  }
  if (app.fullscreen) {
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromWindow(app.hwnd, MONITOR_DEFAULTTONEAREST), &mi);
    SetWindowPos(app.hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                 mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_NOOWNERZORDER | SWP_NOACTIVATE);
  }
  mar::Config next = app.cfg;
  DetectDisplay(next, app.hwnd, KeepPortrait(app, next));
  ApplyConfig(app, next);  // with display_auto, a new size is applied like a panel edit
  UpdateStats(app);        // notice bar without waiting for the next tick
}

LRESULT CALLBACK LogWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  App* app = g_app;
  switch (msg) {
    case WM_CREATE: {
      HWND list = CreateWindowExW(0, L"LISTBOX", nullptr,
                                  WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL | LBS_NOINTEGRALHEIGHT | LBS_NOSEL,
                                  0, 0, 0, 0, hwnd, nullptr, nullptr, nullptr);
      HFONT font = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY,
                               FIXED_PITCH, L"Consolas");
      SendMessageW(list, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
      SendMessageW(list, LB_SETHORIZONTALEXTENT, 3000, 0);
      if (app) app->list = list;
      return 0;
    }
    case WM_SIZE:
      if (app && app->list) MoveWindow(app->list, 0, 0, LOWORD(lp), HIWORD(lp), TRUE);
      return 0;
    case WM_APP_LOG: {
      std::unique_ptr<std::string> line(reinterpret_cast<std::string*>(lp));
      if (app && app->list) {
        const std::wstring w = mar::Utf8ToWide(*line);
        LRESULT idx = SendMessageW(app->list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(w.c_str()));
        if (SendMessageW(app->list, LB_GETCOUNT, 0, 0) > kMaxLogLines) SendMessageW(app->list, LB_DELETESTRING, 0, 0);
        SendMessageW(app->list, LB_SETTOPINDEX, static_cast<WPARAM>(idx), 0);
      }
      return 0;
    }
    case WM_CLOSE:
      ShowWindow(hwnd, SW_HIDE);  // F2 brings it back; closing the video window quits
      return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK VideoWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  App* app = g_app;
  if (app && app->taskbar_created && msg == app->taskbar_created) {  // Explorer restarted
    app->tray_added = false;
    UpdateTray(*app, app->video.stats().streaming);
    return 0;
  }
  // MVP 6: keys go to the Mac while keyboard forwarding is active (before the panel and shortcuts).
  if (app && HandleKeyboardMessage(*app, hwnd, msg, wp, lp)) return 0;
  if (app && msg == WM_KILLFOCUS) ReleaseKeys(*app, "window lost focus");
  // Mouse / keyboard for the settings panel (it consumes keys only while a text field is active).
  if (app && msg >= WM_KEYFIRST && msg <= WM_MOUSELAST && app->overlay.OnWindowMessage(hwnd, msg, wp, lp)) return 0;
  if (app && (msg == WM_MOUSELEAVE || msg == WM_SETFOCUS || msg == WM_KILLFOCUS))
    app->overlay.OnWindowMessage(hwnd, msg, wp, lp);
  switch (msg) {
    case WM_POWERBROADCAST:
      if (app) {
        if (wp == PBT_APMSUSPEND) OnSuspend(*app);
        else if (wp == PBT_APMRESUMEAUTOMATIC) OnResume(*app, "PBT_APMRESUMEAUTOMATIC");
        else if (wp == PBT_APMRESUMESUSPEND) OnResume(*app, "PBT_APMRESUMESUSPEND");
      }
      return TRUE;
    case WM_POINTERDOWN:
    case WM_POINTERUPDATE:
    case WM_POINTERUP:
      if (app && HandlePointer(*app, msg, wp)) return 0;
      break;
    case WM_POINTERCAPTURECHANGED:
      if (app) app->gestures.Reset();
      break;
    case 0x02CC:  // WM_TABLET_QUERYSYSTEMGESTURESTATUS: no press-and-hold ring / flicks over the video
      if (app && app->cfg.touch_control)
        return 0x00000001 | 0x00000008 | 0x00000010 | 0x00010000;  // PRESSANDHOLD, PENTAP, PENBARREL, FLICKS off
      break;
    case WM_SIZE:
      if (app) app->video.NotifyResize();
      return 0;
    case WM_ERASEBKGND:
      return 1;  // the swap chain paints the client area
    case WM_APP_NETCHANGE:
      SetTimer(hwnd, kDebounceTimer, kDebounceMs, nullptr);  // restarts the debounce window
      return 0;
    case WM_APP_RESTART_SERVER:
      if (app && !app->suspended) SetTimer(hwnd, kRestartTimer, 500, nullptr);
      return 0;
    case WM_APP_UI_ACTION: {
      std::unique_ptr<mar::ui::UiAction> a(reinterpret_cast<mar::ui::UiAction*>(lp));
      if (app) HandleUiAction(*app, *a);
      return 0;
    }
    case WM_APP_SERVER_STARTED: {
      std::unique_ptr<mar::Config> c(reinterpret_cast<mar::Config*>(lp));
      if (app && wp == WM_SERVER_STOPPED_WP) OnServerStopped(*app);
      else if (app) OnServerStarted(*app, wp != 0, std::move(c));
      return 0;
    }
    case WM_DISPLAYCHANGE:  // resolution / orientation changed or another monitor configuration
      // MVP 5: debounced (OnDisplaySettled). The picture follows the window at once (WM_SIZE).
      if (app) SetTimer(hwnd, kDisplayTimer, kDisplayDebounceMs, nullptr);
      break;
    case WM_APP_AUDIO_DEVICES:
      if (app) RefreshAudioDevices(*app);
      return 0;
    case WM_APP_TRAY:
      if (!app) return 0;
      switch (LOWORD(lp)) {
        case WM_CONTEXTMENU:
        case WM_RBUTTONUP:
          ShowTrayMenu(*app);
          break;
        case NIN_SELECT:
        case NIN_KEYSELECT:
        case WM_LBUTTONDBLCLK:
          ShowMainWindow(*app);
          break;
      }
      return 0;
    case WM_TIMER:
      if (!app) return 0;
      if (wp == kDebounceTimer) {
        KillTimer(hwnd, kDebounceTimer);
        Readvertise(*app, false);
      } else if (wp == kStatsTimer) {
        UpdateStats(*app);
      } else if (wp == kDisplayTimer) {
        KillTimer(hwnd, kDisplayTimer);
        OnDisplaySettled(*app);
      } else if (wp == kRestartTimer) {
        KillTimer(hwnd, kRestartTimer);
        RestartServerAsync(*app, "connection reset");
      } else if (wp == kResumeTimer) {
        OnResumeTimer(*app);
      } else if (wp == kResumeCheckTimer) {
        KillTimer(hwnd, kResumeCheckTimer);
        const int step = ++app->resume_refresh_step;
        if (app->server.open_connections.load() > 0) {
          // A sender is connected, so discovery worked; a goodbye now could end its session.
          spdlog::info("Power: mDNS refresh after resume ({}/{}) skipped: a sender is connected", step,
                       kResumeRefreshCount);
          break;
        }
        const int n = Readvertise(*app, true);  // withdraw + register again, on the current interface list
        spdlog::info("Power: mDNS refresh after resume ({}/{}): {}", step, kResumeRefreshCount,
                     n > 0 ? "re-registered on " + std::to_string(n) + " interface(s)" : std::string("no usable interface"));
        if (step < kResumeRefreshCount) SetTimer(hwnd, kResumeCheckTimer, kResumeRefreshMs[step], nullptr);
      } else if (wp == kPairTimer) {
        UpdateStats(*app);
        if (--app->pair_ticks <= 0 || app->touch.status().state == mar::input::TouchSender::State::Connected) {
          KillTimer(hwnd, kPairTimer);
          app->pair_ticks = 0;
        }
      } else if (wp == kTouchTimer) {
        app->touch.SetTarget(app->server.client_ip());
        if (app->gestures.busy() && !app->video.stats().streaming) app->gestures.Reset();
        app->gestures.Tick(SteadyMs());
      } else if (wp == kSaveTimer) {
        KillTimer(hwnd, kSaveTimer);
        if (!mar::SaveConfig(app->cfg)) spdlog::warn("Could not save {}", mar::WideToUtf8(mar::ConfigPath()));
      }
      return 0;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
      if (app && HandleKey(*app, wp, lp)) return 0;
      break;
    case WM_DESTROY:
      if (app) {
        KillTimer(hwnd, kSaveTimer);
        mar::SaveConfig(app->cfg);
        RemoveTray(*app);
      }
      PostQuitMessage(0);
      return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

// Command line of a relaunch after resume (RelaunchAfterResume).
struct LaunchArgs {
  bool after_resume = false;
  DWORD wait_pid = 0;
  bool has_placement = false;
  RECT rect{};
  UINT show = SW_SHOWNORMAL;
  bool fullscreen = false;
};

LaunchArgs ParseLaunchArgs() {
  LaunchArgs a;
  int argc = 0;
  LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  if (!argv) return a;
  for (int i = 1; i < argc; ++i) {
    const std::wstring s = argv[i];
    if (s == L"--after-resume") {
      a.after_resume = true;
    } else if (s == L"--fullscreen") {
      a.fullscreen = true;
    } else if (s == L"--wait-pid" && i + 1 < argc) {
      a.wait_pid = static_cast<DWORD>(std::wcstoul(argv[++i], nullptr, 10));
    } else if (s == L"--placement" && i + 1 < argc) {
      long l, t, r, b;
      unsigned show;
      if (swscanf_s(argv[++i], L"%ld,%ld,%ld,%ld,%u", &l, &t, &r, &b, &show) == 5 && r > l && b > t) {
        a.has_placement = true;
        a.rect = RECT{l, t, r, b};
        a.show = show;
      }
    }
  }
  LocalFree(argv);
  return a;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
  const LaunchArgs launch = ParseLaunchArgs();
  if (launch.wait_pid) {
    // Relaunch after resume: let the old process finish (it releases the ports and the mutex).
    if (HANDLE old = OpenProcess(SYNCHRONIZE, FALSE, launch.wait_pid)) {
      WaitForSingleObject(old, 20000);
      CloseHandle(old);
    }
  }
  // Single instance: two receivers can both bind TCP 7000 (SO_REUSEADDR) and advertise the same
  // name, and the Mac then streams to whichever it picks.
  HANDLE instance_mutex = CreateMutexW(nullptr, TRUE, L"Local\\my-airplay-receiver.single-instance");
  for (int i = 0; launch.after_resume && instance_mutex && GetLastError() == ERROR_ALREADY_EXISTS && i < 20; ++i) {
    CloseHandle(instance_mutex);  // the old process is still quitting
    Sleep(250);
    instance_mutex = CreateMutexW(nullptr, TRUE, L"Local\\my-airplay-receiver.single-instance");
  }
  if (instance_mutex && GetLastError() == ERROR_ALREADY_EXISTS && launch.after_resume) {
    CloseHandle(instance_mutex);
    return 0;  // another instance runs: never show a message box from an automatic relaunch
  }
  if (instance_mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
    MessageBoxW(nullptr, L"my-airplay-receiver가 이미 실행 중입니다.\n작업 표시줄 알림 영역(트레이)의 아이콘을 확인하세요.",
                L"my-airplay-receiver", MB_OK | MB_ICONINFORMATION);
    CloseHandle(instance_mutex);
    return 0;
  }
  WSADATA wsa{};
  WSAStartup(MAKEWORD(2, 2), &wsa);
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

  auto app_ptr = std::make_unique<App>();
  App& app = *app_ptr;
  g_app = &app;
  app.taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");

  WNDCLASSEXW lc{sizeof(lc)};
  lc.lpfnWndProc = LogWndProc;
  lc.hInstance = inst;
  lc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  lc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
  lc.lpszClassName = L"MyAirPlayReceiverLog";
  RegisterClassExW(&lc);
  app.log_wnd = CreateWindowExW(WS_EX_TOOLWINDOW, lc.lpszClassName, L"my-airplay-receiver log (F2)",
                                WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 1000, 420, nullptr, nullptr, inst,
                                nullptr);
  mar::InitLogging(&AppendLog);

  WNDCLASSEXW wc{sizeof(wc)};
  wc.style = CS_DBLCLKS;
  wc.lpfnWndProc = VideoWndProc;
  wc.hInstance = inst;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
  wc.lpszClassName = L"MyAirPlayReceiverVideo";
  RegisterClassExW(&wc);
  app.hwnd = CreateWindowExW(0, wc.lpszClassName, L"my-airplay-receiver", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT,
                             CW_USEDEFAULT, 1280, 760, nullptr, nullptr, inst, nullptr);

  spdlog::info("my-airplay-receiver {} starting. Log dir: {}", MAR_VERSION, mar::WideToUtf8(mar::LogDirectory()));
  app.cfg = mar::LoadOrCreateConfig();
  app.monitor_portrait = mar::QueryWindowMonitorMode(app.hwnd).portrait();
  DetectDisplay(app.cfg, app.hwnd, KeepPortrait(app, app.cfg));
  mar::ApplyAutoDisplay(app.cfg);
  spdlog::info("Config: {} | name=\"{}\" deviceid={} port={} bind={} mdns={} hw_decode={} vsync={} video_sync={} latency={}ms "
               "late_drop={}ms audio_offset={}ms audio_device={} muted={} block_new={} on_top={} hud={}",
               mar::WideToUtf8(mar::ConfigPath()), app.cfg.device_name, app.cfg.device_id, app.cfg.airplay_port,
               mar::ToString(app.cfg.bind_mode), mar::ToString(app.cfg.mdns_backend), app.cfg.hw_decode,
               app.cfg.vsync, app.cfg.video_sync, app.cfg.av_latency_ms, app.cfg.late_drop_ms, app.cfg.audio_offset_ms,
               app.cfg.audio_device_id.empty() ? "default" : app.cfg.audio_device_name, app.cfg.audio_muted,
               app.cfg.block_new_connections, app.cfg.always_on_top, app.cfg.show_hud);
  if (app.cfg.mdns_backend != mar::MdnsBackend::DnsApi) {
    spdlog::warn("mdns_backend '{}' is not implemented yet; using dnsapi", mar::ToString(app.cfg.mdns_backend));
  }

  if (launch.after_resume)
    spdlog::info("Power: started again after sleep (previous process {}), window and settings restored",
                 launch.wait_pid);
  if (launch.has_placement) {
    WINDOWPLACEMENT wp{sizeof(wp)};
    wp.showCmd = launch.show;
    wp.rcNormalPosition = launch.rect;
    SetWindowPlacement(app.hwnd, &wp);  // also shows it (or not: SW_HIDE when it was in the tray)
  } else {
    ShowWindow(app.hwnd, show);
  }
  if (!launch.after_resume) ShowWindow(app.log_wnd, SW_SHOWNOACTIVATE);
  UpdateWindow(app.hwnd);
  if (app.cfg.always_on_top) SetTopmost(app, true);

  // Overlay first: the video render thread starts drawing it as soon as it is visible.
  app.overlay.Configure(
      app.hwnd,
      [](const mar::ui::UiAction& a) {  // render thread -> window thread
        if (!g_app) return;
        auto* copy = new mar::ui::UiAction(a);
        if (!PostMessageW(g_app->hwnd, WM_APP_UI_ACTION, 0, reinterpret_cast<LPARAM>(copy))) delete copy;
      },
      [] {
        if (g_app) g_app->video.RequestOverlayRedraw();
      });
  app.overlay.SetHudVisible(app.cfg.show_hud);
  app.overlay.SetIdleScreenEnabled(app.cfg.idle_screen);
  app.video.SetOverlay(&app.overlay);

  mar::video::VideoOptions vopts;
  vopts.hw_decode = app.cfg.hw_decode;
  vopts.vsync = app.cfg.vsync;
  vopts.video_sync = app.cfg.video_sync;
  vopts.late_drop_ms = app.cfg.late_drop_ms;
  vopts.latency_ms = app.cfg.av_latency_ms;
  app.video.SetRotation(app.cfg.video_rotation, app.cfg.rotate_to_fill);
  if (!app.video.Init(app.hwnd, vopts, &app.clock)) {
    spdlog::error("Video renderer init failed; mirroring video will not be shown");
  }
  mar::audio::AudioOptions aopts;
  aopts.latency_ms = app.cfg.av_latency_ms;
  aopts.offset_ms = app.cfg.audio_offset_ms;
  aopts.device_id = app.cfg.audio_device_id;
  app.audio.SetMuted(app.cfg.audio_muted);
  app.audio.SetDeviceListChangedCallback([] {
    if (g_app && g_app->hwnd) PostMessageW(g_app->hwnd, WM_APP_AUDIO_DEVICES, 0, 0);
  });
  app.audio.Init(&app.clock, aopts);

  app.server.SetBlockNewConnections(app.cfg.block_new_connections);
  if (!StartServer(app, app.cfg)) {
    spdlog::error("AirPlay server did not start. Quit other AirPlay receivers and restart this app.");
  }
  app.active_cfg = app.cfg;
  PushOverlayConfig(app);
  RefreshAudioDevices(app);

  if (!app.touch.Start()) spdlog::warn("Touch control unavailable (UDP socket)");
  ApplyTouchConfig(app, app.cfg);
  if (app.cfg.touch_control) spdlog::info("Touch control on (UDP {})", app.cfg.touch_port);
  if (app.cfg.keyboard_control) spdlog::info("Keyboard forwarding on (UDP {})", app.cfg.touch_port);

  app.advertiser = std::make_unique<mar::discovery::DnsApiAdvertiser>(nullptr);
  // Sleep / resume notices (WM_POWERBROADCAST); also delivered on Modern Standby systems.
  app.power_notify = RegisterSuspendResumeNotification(app.hwnd, DEVICE_NOTIFY_WINDOW_HANDLE);
  app.monitor.Start([] {
    if (g_app && g_app->hwnd) PostMessageW(g_app->hwnd, WM_APP_NETCHANGE, 0, 0);
  });
  Readvertise(app, true);
  UpdateStats(app);  // idle screen data right away, not after the first 1 s tick
  SetTimer(app.hwnd, kStatsTimer, 1000, nullptr);
  if (launch.fullscreen && launch.show != SW_HIDE) ToggleFullscreen(app);
  if (launch.after_resume) {
    // Same follow-up as an in-process resume: Windows' mDNS responder may drop fresh
    // registrations right after a resume, so register again at +10/30/60 s.
    app.resume_refresh_step = 0;
    SetTimer(app.hwnd, kResumeCheckTimer, kResumeRefreshMs[0], nullptr);
  }
  spdlog::info("Shortcuts: F1 settings, F2 log, F3 HUD, F11/Esc fullscreen, Ctrl+T always on top, Ctrl+H HW/SW, M mute, Ctrl+Alt+K keyboard to Mac");

  MSG msg;
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    if ((msg.message == WM_KEYDOWN || msg.message == WM_SYSKEYDOWN) && msg.hwnd != app.hwnd) {
      if (HandleKey(app, msg.wParam, msg.lParam)) continue;  // shortcuts also work while the log has focus
    }
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }

  spdlog::info("Shutting down");
  app.monitor.Stop();
  if (app.power_notify) UnregisterSuspendResumeNotification(app.power_notify);
  app.advertiser->WithdrawAll();
  if (app.server_worker.joinable()) app.server_worker.join();
  app.gestures.Reset();  // release any held Mac button before the socket goes away
  ReleaseKeys(app, "shutting down");
  app.touch.Stop();
  app.server.Stop();
  app.audio.Shutdown();
  app.video.Shutdown();
  app.log_wnd = nullptr;
  spdlog::shutdown();
  g_app = nullptr;
  CoUninitialize();
  WSACleanup();
  CloseHandle(instance_mutex);
  return 0;
}
