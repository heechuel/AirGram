#pragma once
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "audio/audio_devices.h"
#include "common/config.h"
#include "video/overlay_hook.h"

namespace mar::ui {

// Values shown by the statistics HUD (F3); filled once per second by the app.
struct HudInfo {
  bool streaming = false;
  int width = 0, height = 0;
  bool h265 = false, hw = false, vp = false;
  int rotation = 0;          // picture rotation on screen (MVP 5)
  bool vp_rotation = false;  // rotated by the Video Processor itself
  double fps = 0;
  std::uint64_t late_drop = 0, forced = 0;
  double video_offset_ms = 0;
  bool audio_active = false;
  double audio_sync_ms = 0;
  std::string audio_device;
  bool audio_default = true;
  bool muted = false;
  int port = 0;
  bool blocking = false;
  std::string advertised;  // display size the server advertises, e.g. "자동 1920x1080 @60fps"
  // Touch / pen control (MVP 4): shown in the HUD and the "터치/펜" tab while enabled.
  bool touch_enabled = false;
  bool touch_connected = false;
  std::string touch_status;  // e.g. "연결됨 · 3 ms · 192.168.0.5 · 대상 화면 1470x956 pt"
  // Mac displays reported by mac-touch-agent (F1 > 터치 / 펜 > 터치 대상 drop-down).
  struct TouchDisplay {
    std::uint32_t id = 0;
    std::string name;   // as macOS names it
    std::string label;  // name, size and tags for the list
  };
  std::vector<TouchDisplay> touch_displays;
  std::uint32_t touch_list_version = 0;
  std::uint32_t touch_auto_display = 0;  // what "자동" resolves to now (0 = agent decides)
  bool touch_selection_missing = false;
  bool touch_paused = false;  // connected, but paused in the Mac menu bar app
  // Keyboard forwarding (MVP 6): shown in the HUD, the idle screen and F1 > 입력 제어 while enabled.
  bool keyboard_enabled = false;
  bool keyboard_ok = false;       // ready or forwarding (green), else a warning / hint
  bool keyboard_forwarding = false;  // keys go to the Mac right now
  std::string keyboard_status;    // e.g. "Mac으로 전달 중 · Ctrl=Command · 한/영=Ctrl+Space"

  // Idle (home) screen, shown while no video picture is on screen (1.2).
  bool picture = false;          // a decoded frame is on screen
  std::string device_name;       // name advertised to senders
  bool adv_auto = false;         // advertised display size follows this monitor
  int adv_width = 0, adv_height = 0, adv_fps = 0;
  bool adv_h265 = false;
  struct NetInterface {
    std::string kind;  // "Wi-Fi", "유선", "Thunderbolt", "기타"
    std::string ipv4;
    std::string description;  // adapter name
  };
  std::vector<NetInterface> interfaces;  // interfaces mDNS advertises on
  bool server_failed = false;            // the AirPlay server could not be (re)started
  bool server_restarting = false;        // a restart is in progress
  bool suspended = false;                // asleep / waiting for the network after resume
  bool connecting = false;               // a sender is connected, no picture yet
  std::string client_ip;                 // that sender's address

  // Notice bar over the video (MVP 5): orientation changed during mirroring, portrait fallback.
  // Empty text = no bar. button: optional action (UiAction::NoticeAction); the bar can always be
  // dismissed (UiAction::NoticeDismiss).
  std::string notice;
  std::string notice_button;
  bool notice_warn = false;
};

// What the idle screen shows, derived from HudInfo (pure function, unit tested).
struct HomeModel {
  enum class Tone { Ok, Info, Warn, Error, Muted };
  Tone badge_tone = Tone::Ok;
  std::string badge;        // e.g. "AirPlay 연결 대기 중"
  std::string device_name;  // shown next to the badge
  std::string connect_hint;  // step 2 of the connection guide (names the receiver)
  std::string resolution;    // e.g. "자동 1920x1080 · 60fps · HEVC"
  std::vector<std::string> network;  // one line per interface; empty: no usable network
  Tone touch_tone = Tone::Muted;
  std::string touch;
  Tone keyboard_tone = Tone::Muted;  // MVP 6
  std::string keyboard;
};
HomeModel BuildHomeModel(const HudInfo& h);

// Something the user did in the panel; handled on the window thread.
struct UiAction {
  // OpenSettings / ToggleHud / ToggleLog: idle screen buttons, same as F1 / F3 / F2.
  // PairTouch: F1 > 터치 / 펜 "페어링" (cfg holds the new code with touch control on): apply, then Ping at once.
  enum class Kind {
    ConfigChanged, Disconnect, ApplyRestart, Readvertise, OpenLogFolder, OpenSettings, ToggleHud, ToggleLog, PairTouch,
    NoticeAction, NoticeDismiss
  };
  Kind kind = Kind::ConfigChanged;
  Config cfg;  // ConfigChanged: the complete edited configuration
};

// Dear ImGui settings panel (F1), statistics HUD (F3) and idle (home) screen, drawn into the video
// swap chain. The idle screen is drawn only on the renderer's no-picture path (idle == true); video
// frames never run its code.
//
// Threading: ImGui itself only runs on the video render thread (OverlayRender). The window thread
// talks to it through thread-safe calls: OnWindowMessage queues input events (ImGui's own Win32
// backend is not used because it must run on the window's thread and would need the render
// thread to share its input state), Set* update the data model, and panel edits come back as
// UiAction through the action handler (called on the render thread; the app posts them to the
// window thread).
class Overlay final : public video::IOverlayRenderer {
 public:
  using ActionHandler = std::function<void(const UiAction&)>;

  Overlay();
  ~Overlay() override;

  // Window thread, before the renderer starts using the overlay.
  void Configure(HWND hwnd, ActionHandler on_action, std::function<void()> request_redraw);

  // Window thread.
  void SetPanelVisible(bool v);
  void SetHudVisible(bool v);
  bool panel_visible() const { return panel_visible_.load(); }
  bool hud_visible() const { return hud_visible_.load(); }
  // Opens the "터치 / 펜" tab with the keyboard in the first pairing code box (next panel frame).
  void ShowPairingCode();
  void SetConfig(const Config& cfg, const Config& active);  // active = what the server runs with
  void SetAudioDevices(std::vector<audio::AudioDevice> devices);
  void SetHud(const HudInfo& hud);
  // config idle_screen: draw the idle screen while no video picture is on screen.
  void SetIdleScreenEnabled(bool v);
  // True while the idle screen was drawn on the last overlay frame (any thread).
  bool idle_screen_shown() const { return idle_shown_.load(); }
  // Notice bar (HudInfo::notice) on screen, and whether a client point is on it (any thread): touch
  // there goes to the bar, not to the Mac.
  bool notice_shown() const { return notice_visible_.load(); }
  bool NoticeContains(int x, int y) const;
  // Feeds a window message to the panel / idle screen. Returns true if the panel consumed it (text
  // input). While only the idle screen is shown, just mouse input is taken (keys stay shortcuts).
  bool OnWindowMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

  // IOverlayRenderer (render thread).
  bool OverlayVisible() const override {
    return panel_visible_.load() || hud_visible_.load() || notice_visible_.load();
  }
  bool OverlayInteractive() const override { return panel_visible_.load(); }
  bool OverlayIdleScreen() const override { return idle_enabled_.load(); }
  void OverlayRender(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11RenderTargetView* rtv, int width,
                     int height, bool idle) override;
  void OverlayIdleHidden() override;
  void OverlayShutdown() override;

  // Font candidates tried in order before ImGui's built-in font (default: Malgun Gothic, then
  // Gulim). Set before the first render; used by tests to simulate a PC without Korean fonts.
  void SetFontCandidates(std::vector<std::wstring> paths);
  // Font file actually loaded ("" = ImGui built-in font, Korean shown as '?').
  std::string loaded_font() const;

 private:
  struct InputEvent {
    enum Type { MousePos, MouseButton, Wheel, Key, Char, Focus } type;
    float x = 0, y = 0;
    int code = 0;  // button index, ImGuiKey, or UTF-16 unit
    bool down = false;
    bool ctrl = false, shift = false, alt = false;
  };

  bool InitImGui(ID3D11Device* device, ID3D11DeviceContext* context);
  void DrainInput();
  void DrawHud(const HudInfo& hud);
  void DrawPanel();
  void DrawIdleScreen(const HudInfo& hud);
  void DrawNotice(const HudInfo& hud);
  void Emit(UiAction::Kind kind);
  void PushEvent(const InputEvent& e);

  HWND hwnd_ = nullptr;
  ActionHandler on_action_;
  std::function<void()> request_redraw_;
  std::atomic<bool> panel_visible_{false};
  std::atomic<bool> hud_visible_{false};
  std::atomic<bool> want_text_{false};
  std::atomic<bool> show_pairing_req_{false};
  std::atomic<bool> idle_enabled_{true};
  std::atomic<bool> idle_shown_{false};
  std::atomic<bool> notice_visible_{false};
  // Notice bar rectangle in client pixels, written by the render thread.
  std::atomic<int> notice_l_{0}, notice_t_{0}, notice_r_{0}, notice_b_{0};
  bool mouse_tracked_ = false;  // window thread

  mutable std::mutex mu_;  // guards everything below until the render-thread section
  std::deque<InputEvent> events_;
  Config cfg_in_, active_;
  std::uint64_t cfg_version_ = 0;
  std::vector<audio::AudioDevice> devices_;
  HudInfo hud_;
  std::string loaded_font_;
  std::vector<std::wstring> font_candidates_;

  // Render thread only.
  bool initialized_ = false;
  bool init_failed_ = false;
  void* ctx_ = nullptr;  // ImGuiContext*
  Config edit_;
  Config edit_active_;
  std::vector<audio::AudioDevice> edit_devices_;
  std::uint64_t edit_version_ = 0;
  char name_buf_[128] = {};
  // Pairing code boxes [XXXX] - [XXXX] - [XXXX] (ui/pairing_input.h). A box may briefly hold more
  // than four symbols (typing past the end, Ctrl+V); its edit callback spreads them over the boxes.
  char pair_buf_[3][32] = {};
  int pair_focus_ = -1;            // box to focus on the next frame
  int pair_caret_box_ = -1;        // box whose caret is set once it is active (then -1)
  int pair_active_box_ = -1;       // box being edited on the previous frame (Ctrl+V detection)
  bool pair_focus_select_ = true;  // select its text (moving forward) or caret at the end (Backspace)
  std::int64_t pair_started_ns_ = 0;  // "페어링" pressed (feedback while the agent answers)
  bool show_token_ = false;
  void DrawPairingCode(const HudInfo& hud, float s);
  void CommitPairingBoxes(bool pair_now);
  std::int64_t last_frame_ns_ = 0;
  bool input_was_live_ = false;  // panel or idle screen took input on the previous frame
  float idle_content_h_ = 0;     // idle screen height measured on the previous frame (centering)
};

}  // namespace mar::ui
