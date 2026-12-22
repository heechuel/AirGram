#include "ui/overlay.h"

#include <algorithm>
#include <cfloat>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <spdlog/spdlog.h>

#include "common/strings.h"
#include "sync/media_clock.h"
#include "ui/pairing_input.h"

namespace mar::ui {
namespace {

constexpr std::size_t kMaxQueuedEvents = 512;
constexpr float kBaseFontSize = 17.0f;

struct Resolution {
  int w, h;
  const char* label;
};
constexpr Resolution kResolutions[] = {
    {1280, 720, "1280 x 720 (HD)"},
    {1920, 1080, "1920 x 1080 (Full HD)"},
    {2560, 1600, "2560 x 1600 (MacBook Retina)"},
    {3840, 2160, "3840 x 2160 (4K)"},
};

struct BindChoice {
  BindMode mode;
  const char* label;
};
constexpr BindChoice kBindModes[] = {
    {BindMode::Auto, "자동 (유선 우선)"},
    {BindMode::WiFi, "Wi-Fi"},
    {BindMode::Wired, "유선 (Ethernet / Thunderbolt)"},
    {BindMode::Thunderbolt, "Thunderbolt 브리지만"},
};

constexpr ImVec4 Rgb(unsigned v, float a = 1.0f) {
  return ImVec4(static_cast<float>((v >> 16) & 0xFF) / 255.0f, static_cast<float>((v >> 8) & 0xFF) / 255.0f,
                static_cast<float>(v & 0xFF) / 255.0f, a);
}

// Palette shared by the panel, HUD and idle screen (docs/mvp4-phase2-ui-design.md 3.4).
constexpr ImVec4 kBg = Rgb(0x16181D);      // idle background (renderer clear colour)
constexpr ImVec4 kCard = Rgb(0x1F232B);    // cards, windows
constexpr ImVec4 kBorder = Rgb(0x2C313B);
constexpr ImVec4 kText = Rgb(0xE6E8EC);
constexpr ImVec4 kDim = Rgb(0x9AA3B2);
constexpr ImVec4 kAccent = Rgb(0x4C8DFF);
constexpr ImVec4 kOk = Rgb(0x3CCB7F);
constexpr ImVec4 kWarn = Rgb(0xF2B544);
constexpr ImVec4 kErr = Rgb(0xF0605D);

ImVec4 ToneColor(HomeModel::Tone t) {
  switch (t) {
    case HomeModel::Tone::Ok: return kOk;
    case HomeModel::Tone::Info: return kAccent;
    case HomeModel::Tone::Warn: return kWarn;
    case HomeModel::Tone::Error: return kErr;
    case HomeModel::Tone::Muted: return kDim;
  }
  return kDim;
}

// Dark theme: rounded windows / frames, roomy padding, low-contrast borders, one blue accent.
void ApplyTheme(ImGuiStyle& st) {
  ImGui::StyleColorsDark(&st);
  st.WindowRounding = 10.0f;
  st.ChildRounding = 10.0f;
  st.FrameRounding = 6.0f;
  st.PopupRounding = 8.0f;
  st.GrabRounding = 6.0f;
  st.TabRounding = 6.0f;
  st.ScrollbarRounding = 8.0f;
  st.WindowPadding = ImVec2(16, 14);
  st.FramePadding = ImVec2(10, 6);
  st.ItemSpacing = ImVec2(10, 8);
  st.ItemInnerSpacing = ImVec2(8, 6);
  st.WindowBorderSize = 1.0f;
  st.ChildBorderSize = 1.0f;
  st.PopupBorderSize = 1.0f;
  st.FrameBorderSize = 0.0f;
  st.SeparatorTextBorderSize = 1.0f;
  st.WindowTitleAlign = ImVec2(0.0f, 0.5f);

  ImVec4* c = st.Colors;
  c[ImGuiCol_Text] = kText;
  c[ImGuiCol_TextDisabled] = kDim;
  c[ImGuiCol_WindowBg] = Rgb(0x1B1E25);
  c[ImGuiCol_ChildBg] = kCard;
  c[ImGuiCol_PopupBg] = Rgb(0x1F232B, 0.98f);
  c[ImGuiCol_Border] = kBorder;
  c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_FrameBg] = Rgb(0x262B34);
  c[ImGuiCol_FrameBgHovered] = Rgb(0x2E3440);
  c[ImGuiCol_FrameBgActive] = Rgb(0x353C4A);
  c[ImGuiCol_TitleBg] = kBg;
  c[ImGuiCol_TitleBgActive] = kCard;
  c[ImGuiCol_TitleBgCollapsed] = kBg;
  c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_ScrollbarGrab] = Rgb(0x3A4150);
  c[ImGuiCol_ScrollbarGrabHovered] = Rgb(0x465063);
  c[ImGuiCol_ScrollbarGrabActive] = Rgb(0x525D73);
  c[ImGuiCol_CheckMark] = kAccent;
  c[ImGuiCol_SliderGrab] = kAccent;
  c[ImGuiCol_SliderGrabActive] = Rgb(0x6EA2FF);
  c[ImGuiCol_Button] = Rgb(0x2A303B);
  c[ImGuiCol_ButtonHovered] = Rgb(0x354050);
  c[ImGuiCol_ButtonActive] = Rgb(0x4C8DFF, 0.75f);
  c[ImGuiCol_Header] = Rgb(0x2A3240);
  c[ImGuiCol_HeaderHovered] = Rgb(0x34405A);
  c[ImGuiCol_HeaderActive] = Rgb(0x4C8DFF, 0.6f);
  c[ImGuiCol_Separator] = kBorder;
  c[ImGuiCol_SeparatorHovered] = Rgb(0x4C8DFF, 0.6f);
  c[ImGuiCol_SeparatorActive] = kAccent;
  c[ImGuiCol_ResizeGrip] = Rgb(0x4C8DFF, 0.2f);
  c[ImGuiCol_ResizeGripHovered] = Rgb(0x4C8DFF, 0.6f);
  c[ImGuiCol_ResizeGripActive] = kAccent;
  c[ImGuiCol_Tab] = Rgb(0x222731);
  c[ImGuiCol_TabHovered] = Rgb(0x34405A);
  c[ImGuiCol_TabSelected] = Rgb(0x2C3650);
  c[ImGuiCol_TabSelectedOverline] = kAccent;
  c[ImGuiCol_TabDimmed] = Rgb(0x1F232B);
  c[ImGuiCol_TabDimmedSelected] = Rgb(0x262D3D);
  c[ImGuiCol_TextSelectedBg] = Rgb(0x4C8DFF, 0.35f);
  c[ImGuiCol_NavCursor] = kAccent;
}

ImGuiKey VkToImGuiKey(WPARAM vk) {
  if (vk >= '0' && vk <= '9') return static_cast<ImGuiKey>(ImGuiKey_0 + (vk - '0'));
  if (vk >= 'A' && vk <= 'Z') return static_cast<ImGuiKey>(ImGuiKey_A + (vk - 'A'));
  if (vk >= VK_F1 && vk <= VK_F12) return static_cast<ImGuiKey>(ImGuiKey_F1 + (vk - VK_F1));
  switch (vk) {
    case VK_TAB: return ImGuiKey_Tab;
    case VK_LEFT: return ImGuiKey_LeftArrow;
    case VK_RIGHT: return ImGuiKey_RightArrow;
    case VK_UP: return ImGuiKey_UpArrow;
    case VK_DOWN: return ImGuiKey_DownArrow;
    case VK_PRIOR: return ImGuiKey_PageUp;
    case VK_NEXT: return ImGuiKey_PageDown;
    case VK_HOME: return ImGuiKey_Home;
    case VK_END: return ImGuiKey_End;
    case VK_INSERT: return ImGuiKey_Insert;
    case VK_DELETE: return ImGuiKey_Delete;
    case VK_BACK: return ImGuiKey_Backspace;
    case VK_SPACE: return ImGuiKey_Space;
    case VK_RETURN: return ImGuiKey_Enter;
    case VK_ESCAPE: return ImGuiKey_Escape;
    case VK_CONTROL: return ImGuiKey_LeftCtrl;
    case VK_SHIFT: return ImGuiKey_LeftShift;
    case VK_MENU: return ImGuiKey_LeftAlt;
    default: return ImGuiKey_None;
  }
}

std::wstring WindowsFontPath(const wchar_t* file) {
  wchar_t dir[MAX_PATH] = {};
  if (!GetWindowsDirectoryW(dir, MAX_PATH)) return {};
  return std::wstring(dir) + L"\\Fonts\\" + file;
}

// Reads a whole font file. ImGui is given the bytes instead of the path so a missing or unreadable
// file is detected here (ImGui asserts on a path it cannot open).
bool ReadFontFile(const std::wstring& path, std::vector<char>& out) {
  HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f == INVALID_HANDLE_VALUE) return false;
  LARGE_INTEGER size{};
  bool ok = GetFileSizeEx(f, &size) && size.QuadPart > 1024 && size.QuadPart < (64ll << 20);
  if (ok) {
    out.resize(static_cast<size_t>(size.QuadPart));
    DWORD got = 0;
    ok = ReadFile(f, out.data(), static_cast<DWORD>(out.size()), &got, nullptr) && got == out.size();
  }
  CloseHandle(f);
  return ok;
}

void PendingMark(bool pending) {
  if (!pending) return;
  ImGui::SameLine();
  ImGui::TextColored(kWarn, "재연결 필요");
}

}  // namespace

Overlay::Overlay() = default;
Overlay::~Overlay() = default;

void Overlay::Configure(HWND hwnd, ActionHandler on_action, std::function<void()> request_redraw) {
  hwnd_ = hwnd;
  on_action_ = std::move(on_action);
  request_redraw_ = std::move(request_redraw);
}

void Overlay::SetPanelVisible(bool v) {
  panel_visible_ = v;
  if (!v) want_text_ = false;
  if (request_redraw_) request_redraw_();
}

void Overlay::ShowPairingCode() {
  show_pairing_req_ = true;
  if (request_redraw_) request_redraw_();
}

void Overlay::SetHudVisible(bool v) {
  hud_visible_ = v;
  if (request_redraw_) request_redraw_();
}

void Overlay::SetConfig(const Config& cfg, const Config& active) {
  std::lock_guard lock(mu_);
  cfg_in_ = cfg;
  active_ = active;
  ++cfg_version_;
}

void Overlay::SetAudioDevices(std::vector<audio::AudioDevice> devices) {
  std::lock_guard lock(mu_);
  devices_ = std::move(devices);
}

void Overlay::SetHud(const HudInfo& hud) {
  {
    std::lock_guard lock(mu_);
    hud_ = hud;
  }
  const bool notice = !hud.notice.empty();
  const bool notice_changed = notice_visible_.exchange(notice) != notice;
  if ((hud_visible_ || notice || notice_changed) && request_redraw_) request_redraw_();
}

void Overlay::SetIdleScreenEnabled(bool v) {
  idle_enabled_ = v;
  if (!v) idle_shown_ = false;
  if (request_redraw_) request_redraw_();
}

void Overlay::OverlayIdleHidden() { idle_shown_ = false; }

void Overlay::SetFontCandidates(std::vector<std::wstring> paths) {
  std::lock_guard lock(mu_);
  font_candidates_ = std::move(paths);
}

std::string Overlay::loaded_font() const {
  std::lock_guard lock(mu_);
  return loaded_font_;
}

void Overlay::PushEvent(const InputEvent& e) {
  {
    std::lock_guard lock(mu_);
    if (events_.size() >= kMaxQueuedEvents) events_.pop_front();
    events_.push_back(e);
  }
  if (request_redraw_) request_redraw_();
}

bool Overlay::OnWindowMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  // Mouse capture is per window thread, so it is handled here, not by ImGui.
  if (msg == WM_LBUTTONUP || msg == WM_RBUTTONUP || msg == WM_MBUTTONUP) {
    if (GetCapture() == hwnd) ReleaseCapture();
  }
  const bool panel = panel_visible_.load();
  if (!panel && !idle_shown_.load() && !notice_visible_.load()) return false;
  // Idle screen alone: only the mouse (and touch / pen promoted to mouse) drives its buttons; keys
  // stay window shortcuts and are not queued.
  if (!panel && (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN || msg == WM_KEYUP || msg == WM_SYSKEYUP || msg == WM_CHAR))
    return false;
  const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
  const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
  const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
  InputEvent e{};
  switch (msg) {
    case WM_MOUSEMOVE:
      if (!mouse_tracked_) {
        TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
        mouse_tracked_ = TrackMouseEvent(&tme) != FALSE;
      }
      e.type = InputEvent::MousePos;
      e.x = static_cast<float>(static_cast<short>(LOWORD(lp)));
      e.y = static_cast<float>(static_cast<short>(HIWORD(lp)));
      PushEvent(e);
      return false;
    case WM_MOUSELEAVE:
      mouse_tracked_ = false;
      e.type = InputEvent::MousePos;
      e.x = e.y = -FLT_MAX;
      PushEvent(e);
      return false;
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK:
    case WM_MBUTTONDOWN: case WM_MBUTTONDBLCLK:
      if (!GetCapture()) SetCapture(hwnd);
      e.type = InputEvent::MouseButton;
      e.code = (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK) ? 0
               : (msg == WM_RBUTTONDOWN || msg == WM_RBUTTONDBLCLK) ? 1 : 2;
      e.down = true;
      PushEvent(e);
      return false;
    case WM_LBUTTONUP: case WM_RBUTTONUP: case WM_MBUTTONUP:
      e.type = InputEvent::MouseButton;
      e.code = msg == WM_LBUTTONUP ? 0 : msg == WM_RBUTTONUP ? 1 : 2;
      e.down = false;
      PushEvent(e);
      return false;
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
      e.type = InputEvent::Wheel;
      (msg == WM_MOUSEWHEEL ? e.y : e.x) =
          static_cast<float>(GET_WHEEL_DELTA_WPARAM(wp)) / static_cast<float>(WHEEL_DELTA) * (msg == WM_MOUSEHWHEEL ? -1.f : 1.f);
      PushEvent(e);
      return false;
    case WM_KEYDOWN: case WM_SYSKEYDOWN:
    case WM_KEYUP: case WM_SYSKEYUP: {
      const ImGuiKey key = VkToImGuiKey(wp);
      e.type = InputEvent::Key;
      e.code = static_cast<int>(key);
      e.down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
      e.ctrl = ctrl;
      e.shift = shift;
      e.alt = alt;
      if (key != ImGuiKey_None) PushEvent(e);
      // While a text field is being edited the panel owns the keyboard, except for the panel and
      // window shortcuts that cannot be typed (F1/F2/F3/F5/F11).
      const bool fkey = wp == VK_F1 || wp == VK_F2 || wp == VK_F3 || wp == VK_F5 || wp == VK_F11;
      return want_text_.load() && !fkey;
    }
    case WM_CHAR:
      if (wp > 0 && wp < 0x10000) {
        e.type = InputEvent::Char;
        e.code = static_cast<int>(wp);
        PushEvent(e);
      }
      return want_text_.load();
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
      e.type = InputEvent::Focus;
      e.down = msg == WM_SETFOCUS;
      PushEvent(e);
      return false;
  }
  return false;
}

// ---- Render thread ----------------------------------------------------------------------------

bool Overlay::InitImGui(ID3D11Device* device, ID3D11DeviceContext* context) {
  IMGUI_CHECKVERSION();
  ImGuiContext* ctx = ImGui::CreateContext();
  ctx_ = ctx;
  ImGui::SetCurrentContext(ctx);
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;  // window positions are not persisted (no imgui.ini next to the exe)
  io.LogFilename = nullptr;
  io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange | ImGuiConfigFlags_NavEnableKeyboard;
  io.BackendPlatformName = "mar_win32_bridge";

  ImGuiStyle& style = ImGui::GetStyle();
  ApplyTheme(style);
  const float scale = hwnd_ ? static_cast<float>(GetDpiForWindow(hwnd_)) / 96.0f : 1.0f;
  if (scale > 0.0f) {
    style.ScaleAllSizes(scale);
    style.FontScaleDpi = scale;
  }

  // Malgun Gothic covers Hangul and Latin; glyphs are rasterized on demand (dynamic font atlas),
  // so Korean device names and labels need no glyph-range table. Gulim is the fallback on PCs
  // without Malgun Gothic; without either, ImGui's built-in font is used (Korean shows as '?').
  std::vector<std::wstring> candidates;
  {
    std::lock_guard lock(mu_);
    candidates = font_candidates_;
  }
  if (candidates.empty()) candidates = {WindowsFontPath(L"malgun.ttf"), WindowsFontPath(L"gulim.ttc")};
  std::string font;
  ImFont* f = nullptr;
  for (const auto& path : candidates) {
    std::vector<char> data;
    if (path.empty() || !ReadFontFile(path, data)) continue;
    ImFontConfig fc;
    fc.FontDataOwnedByAtlas = true;
    void* mem = IM_ALLOC(data.size());
    std::memcpy(mem, data.data(), data.size());
    f = io.Fonts->AddFontFromMemoryTTF(mem, static_cast<int>(data.size()), kBaseFontSize, &fc);
    if (f) {
      font = WideToUtf8(path);
      break;
    }
  }
  if (!f) {
    spdlog::warn("No Korean font found (malgun.ttf / gulim.ttc); using the built-in font, Korean text shows as '?'");
    io.Fonts->AddFontDefault();
  }
  style.FontSizeBase = kBaseFontSize;
  {
    std::lock_guard lock(mu_);
    loaded_font_ = font;
  }
  if (!ImGui_ImplDX11_Init(device, context)) {
    spdlog::error("ImGui DX11 backend init failed; settings panel disabled");
    ImGui::DestroyContext(ctx);
    ctx_ = nullptr;
    return false;
  }
  spdlog::info("Overlay ready: Dear ImGui {} (font {}, DPI scale {:.2f})", IMGUI_VERSION,
               font.empty() ? "default" : font, scale);
  return true;
}

void Overlay::DrainInput() {
  std::deque<InputEvent> evs;
  {
    std::lock_guard lock(mu_);
    evs.swap(events_);
  }
  ImGuiIO& io = ImGui::GetIO();
  for (const auto& e : evs) {
    switch (e.type) {
      case InputEvent::MousePos: io.AddMousePosEvent(e.x, e.y); break;
      case InputEvent::MouseButton: io.AddMouseButtonEvent(e.code, e.down); break;
      case InputEvent::Wheel: io.AddMouseWheelEvent(e.x, e.y); break;
      case InputEvent::Key:
        io.AddKeyEvent(ImGuiMod_Ctrl, e.ctrl);
        io.AddKeyEvent(ImGuiMod_Shift, e.shift);
        io.AddKeyEvent(ImGuiMod_Alt, e.alt);
        io.AddKeyEvent(static_cast<ImGuiKey>(e.code), e.down);
        break;
      case InputEvent::Char: io.AddInputCharacterUTF16(static_cast<ImWchar16>(e.code)); break;
      case InputEvent::Focus: io.AddFocusEvent(e.down); break;
    }
  }
}

void Overlay::OverlayRender(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11RenderTargetView* rtv,
                            int width, int height, bool idle) {
  if (init_failed_ || width <= 0 || height <= 0) return;
  if (!initialized_) {
    initialized_ = InitImGui(device, context);
    if (!initialized_) {
      init_failed_ = true;
      return;
    }
  }
  ImGui::SetCurrentContext(static_cast<ImGuiContext*>(ctx_));
  ImGuiIO& io = ImGui::GetIO();
  const std::int64_t now = sync::MediaClock::NowNs();
  io.DeltaTime = last_frame_ns_ ? std::clamp(static_cast<float>((now - last_frame_ns_) / 1e9), 1e-4f, 0.5f) : 1.0f / 60.0f;
  last_frame_ns_ = now;
  io.DisplaySize = ImVec2(static_cast<float>(width), static_cast<float>(height));

  const bool panel = panel_visible_.load();
  const bool idle_draw = idle && idle_enabled_.load();
  idle_shown_ = idle_draw;
  const bool notice_draw = !idle_draw && notice_visible_.load();
  const bool live = panel || idle_draw || notice_draw;  // something on screen takes mouse input
  if (live && !input_was_live_) {
    // Freshly shown: forget stale input state (keys/buttons released while hidden).
    io.ClearInputKeys();
    io.ClearInputMouse();
  }
  input_was_live_ = live;
  if (live) DrainInput();
  else {
    std::lock_guard lock(mu_);
    events_.clear();
  }

  HudInfo hud;
  {
    std::lock_guard lock(mu_);
    hud = hud_;
  }
  ImGui_ImplDX11_NewFrame();
  ImGui::NewFrame();
  if (idle_draw) DrawIdleScreen(hud);  // first: the panel and HUD stay on top of it
  if (hud_visible_) DrawHud(hud);
  if (notice_draw && !hud.notice.empty()) DrawNotice(hud);
  else notice_r_ = notice_l_.load();  // no bar: empty rectangle
  if (panel) DrawPanel();
  ImGui::Render();
  want_text_ = panel_visible_.load() && io.WantTextInput;

  context->OMSetRenderTargets(1, &rtv, nullptr);
  ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
}

void Overlay::OverlayShutdown() {
  if (!initialized_) return;
  ImGui::SetCurrentContext(static_cast<ImGuiContext*>(ctx_));
  ImGui_ImplDX11_Shutdown();
  ImGui::DestroyContext(static_cast<ImGuiContext*>(ctx_));
  ctx_ = nullptr;
  initialized_ = false;
}

void Overlay::Emit(UiAction::Kind kind) {
  if (!on_action_) return;
  UiAction a;
  a.kind = kind;
  a.cfg = edit_;
  on_action_(a);
}

void Overlay::DrawHud(const HudInfo& h) {
  const ImGuiViewport* vp = ImGui::GetMainViewport();
  const float pad = 12.0f * ImGui::GetStyle().FontScaleDpi;
  ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x - pad, vp->WorkPos.y + pad), ImGuiCond_Always,
                          ImVec2(1.0f, 0.0f));
  ImGui::SetNextWindowBgAlpha(0.55f);
  const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                                 ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoMove;
  if (ImGui::Begin("##hud", nullptr, flags)) {
    if (h.streaming) {
      ImGui::Text("%dx%d  %s  %s / %s", h.width, h.height, h.h265 ? "HEVC" : "H.264", h.hw ? "HW" : "SW",
                  h.vp ? "VP" : "shader");
      if (h.rotation != 0)
        ImGui::Text("회전 %d°  (%s)", h.rotation, h.vp_rotation ? "VP" : h.vp ? "VP + 셰이더" : "셰이더");
      ImGui::Text("%.0f fps   late drop %llu   forced %llu", h.fps, static_cast<unsigned long long>(h.late_drop),
                  static_cast<unsigned long long>(h.forced));
      if (h.audio_active)
        ImGui::Text("video offset %+.0f ms   audio sync %+.1f ms", h.video_offset_ms, h.audio_sync_ms);
      else
        ImGui::Text("video offset %+.0f ms   audio -", h.video_offset_ms);
    } else {
      ImGui::TextColored(kDim, "연결 대기 중 (TCP %d)", h.port);
    }
    ImGui::Text("오디오: %s%s%s", h.audio_device.empty() ? "(없음)" : h.audio_device.c_str(),
                h.audio_default ? " (기본 장치)" : "", h.muted ? "  [음소거]" : "");
    if (!h.advertised.empty()) ImGui::TextColored(kDim, "AirPlay 해상도: %s", h.advertised.c_str());
    if (h.blocking) ImGui::TextColored(kWarn, "새 연결 차단 중");
    if (h.touch_enabled)
      ImGui::TextColored(h.touch_connected && !h.touch_paused ? kOk : kWarn, "Mac 에이전트: %s", h.touch_status.c_str());
    if (h.keyboard_enabled)
      ImGui::TextColored(h.keyboard_ok ? kOk : kWarn, "키보드: %s", h.keyboard_status.c_str());
  }
  ImGui::End();
}

bool Overlay::NoticeContains(int x, int y) const {
  if (!notice_visible_.load()) return false;
  return x >= notice_l_.load() && x < notice_r_.load() && y >= notice_t_.load() && y < notice_b_.load();
}

// Notice bar at the top centre of the video (MVP 5): text, an optional action button and "닫기".
// It takes mouse input (touch on it is promoted to mouse by the app), the rest of the picture does not.
void Overlay::DrawNotice(const HudInfo& h) {
  const ImGuiViewport* vp = ImGui::GetMainViewport();
  const float s = ImGui::GetStyle().FontScaleDpi;
  ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + 16 * s), ImGuiCond_Always,
                          ImVec2(0.5f, 0.0f));
  ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(std::max(200.0f, vp->WorkSize.x - 32 * s), FLT_MAX));
  ImGui::SetNextWindowBgAlpha(0.9f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14 * s, 10 * s));
  ImGui::PushStyleColor(ImGuiCol_Border, h.notice_warn ? kWarn : kAccent);
  const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                                 ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove;
  if (ImGui::Begin("##notice", nullptr, flags)) {
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + std::min(560 * s, vp->WorkSize.x - 64 * s));
    ImGui::TextColored(h.notice_warn ? kWarn : kText, "%s", h.notice.c_str());
    ImGui::PopTextWrapPos();
    if (!h.notice_button.empty()) {
      if (ImGui::Button(h.notice_button.c_str())) Emit(UiAction::Kind::NoticeAction);
      ImGui::SameLine();
    }
    if (ImGui::Button(h.notice_button.empty() ? "닫기" : "나중에")) Emit(UiAction::Kind::NoticeDismiss);
    const ImVec2 p = ImGui::GetWindowPos(), sz = ImGui::GetWindowSize();
    notice_l_ = static_cast<int>(p.x);
    notice_t_ = static_cast<int>(p.y);
    notice_r_ = static_cast<int>(p.x + sz.x);
    notice_b_ = static_cast<int>(p.y + sz.y);
  }
  ImGui::End();
  ImGui::PopStyleColor();
  ImGui::PopStyleVar();
}

namespace {

// Text centred horizontally in [x0, x0 + w] at the current cursor line.
void CenteredText(float x0, float w, const ImVec4& color, const std::string& text) {
  const float tw = ImGui::CalcTextSize(text.c_str()).x;
  ImGui::SetCursorPosX(x0 + std::max(0.0f, (w - tw) * 0.5f));
  ImGui::TextColored(color, "%s", text.c_str());
}

// "● text" with a filled dot in the tone colour; text wraps inside the current column.
void DotText(const ImVec4& color, const std::string& text) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const float fs = ImGui::GetFontSize();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  dl->AddCircleFilled(ImVec2(p.x + fs * 0.35f, p.y + fs * 0.55f), fs * 0.28f, ImGui::GetColorU32(color));
  ImGui::SetCursorScreenPos(ImVec2(p.x + fs * 0.9f, p.y));
  ImGui::PushStyleColor(ImGuiCol_Text, color);
  ImGui::TextWrapped("%s", text.c_str());
  ImGui::PopStyleColor();
}

}  // namespace

// Idle (home) screen: status badge + receiver name, a card with how to connect and the current
// settings, quick buttons and a shortcut summary. Centred; folds for small windows.
void Overlay::DrawIdleScreen(const HudInfo& h) {
  const HomeModel m = BuildHomeModel(h);
  const ImGuiViewport* vp = ImGui::GetMainViewport();
  const ImGuiStyle& st = ImGui::GetStyle();
  const float s = st.FontScaleDpi;
  const float W = vp->WorkSize.x, H = vp->WorkSize.y;
  const bool compact = W < 600 * s || H < 460 * s;

  ImGui::SetNextWindowPos(vp->WorkPos);
  ImGui::SetNextWindowSize(vp->WorkSize);
  const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings |
                                 ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNav |
                                 ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove |
                                 ImGuiWindowFlags_NoFocusOnAppearing;
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
  const bool open = ImGui::Begin("##idle", nullptr, flags);
  ImGui::PopStyleVar(2);
  if (!open) {
    ImGui::End();
    return;
  }

  const float margin = 16 * s;
  const float col_w = std::min(600 * s, W - 2 * margin);
  const float x0 = (W - col_w) * 0.5f;
  const float top = std::max(margin, (H - idle_content_h_) * 0.5f);
  ImGui::SetCursorPos(ImVec2(x0, top));
  const float y_start = ImGui::GetCursorPosY();

  // ---- Badge (pill) ----
  {
    const ImVec4 tone = ToneColor(m.badge_tone);
    const float fs = ImGui::GetFontSize();
    const ImVec2 ts = ImGui::CalcTextSize(m.badge.c_str());
    const float pad_x = 14 * s, pad_y = 6 * s, dot = fs * 0.9f;
    const float pill_w = ts.x + dot + 2 * pad_x, pill_h = ts.y + 2 * pad_y;
    ImGui::SetCursorPosX(x0 + (col_w - pill_w) * 0.5f);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + pill_w, p.y + pill_h), ImGui::GetColorU32(ImVec4(tone.x, tone.y, tone.z, 0.14f)),
                      pill_h * 0.5f);
    dl->AddRect(p, ImVec2(p.x + pill_w, p.y + pill_h), ImGui::GetColorU32(ImVec4(tone.x, tone.y, tone.z, 0.45f)),
                pill_h * 0.5f);
    dl->AddCircleFilled(ImVec2(p.x + pad_x + fs * 0.3f, p.y + pill_h * 0.5f), fs * 0.28f, ImGui::GetColorU32(tone));
    dl->AddText(ImVec2(p.x + pad_x + dot, p.y + pad_y), ImGui::GetColorU32(tone), m.badge.c_str());
    ImGui::Dummy(ImVec2(pill_w, pill_h));
  }

  // ---- Receiver name (large) ----
  ImGui::Dummy(ImVec2(0, 4 * s));
  ImGui::PushFont(nullptr, st.FontSizeBase * (compact ? 1.5f : 1.9f));
  CenteredText(x0, col_w, kText, m.device_name);
  ImGui::PopFont();
  ImGui::Dummy(ImVec2(0, (compact ? 6 : 12) * s));

  // ---- Card ----
  ImGui::SetCursorPosX(x0);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(20 * s, 16 * s));
  ImGui::PushStyleColor(ImGuiCol_ChildBg, kCard);
  if (ImGui::BeginChild("##card", ImVec2(col_w, 0),
                        ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding,
                        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoNav)) {
    ImGui::PushFont(nullptr, st.FontSizeBase * 1.15f);
    ImGui::TextColored(kText, "Mac에서 연결하기");
    ImGui::PopFont();
    ImGui::TextColored(kDim, "1.");
    ImGui::SameLine();
    ImGui::TextWrapped("메뉴 막대의 제어 센터 → 화면 미러링");
    ImGui::TextColored(kDim, "2.");
    ImGui::SameLine();
    ImGui::TextWrapped("%s", m.connect_hint.c_str());
    ImGui::Dummy(ImVec2(0, 2 * s));
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0, 2 * s));
    if (ImGui::BeginTable("##info", 2, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_NoSavedSettings)) {
      ImGui::TableSetupColumn("k", ImGuiTableColumnFlags_WidthFixed, 84 * s);
      ImGui::TableSetupColumn("v", ImGuiTableColumnFlags_WidthStretch);
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::TextColored(kDim, "해상도");
      ImGui::TableNextColumn();
      ImGui::TextWrapped("%s", m.resolution.c_str());
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::TextColored(kDim, "네트워크");
      ImGui::TableNextColumn();
      if (m.network.empty()) ImGui::TextColored(kWarn, "광고 중인 네트워크 없음 (케이블·Wi-Fi 연결 확인)");
      for (const auto& line : m.network) ImGui::TextWrapped("%s", line.c_str());
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::TextColored(kDim, "Mac 입력");
      ImGui::TableNextColumn();
      DotText(ToneColor(m.touch_tone), m.touch);
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::TextColored(kDim, "키보드");
      ImGui::TableNextColumn();
      DotText(ToneColor(m.keyboard_tone), m.keyboard);
      ImGui::EndTable();
    }
  }
  ImGui::EndChild();
  ImGui::PopStyleColor();
  ImGui::PopStyleVar();

  // ---- Quick buttons ----
  ImGui::Dummy(ImVec2(0, (compact ? 4 : 10) * s));
  struct QuickButton {
    const char* label;
    UiAction::Kind kind;
  };
  static constexpr QuickButton kButtons[] = {
      {"설정  F1", UiAction::Kind::OpenSettings},
      {"통계 HUD  F3", UiAction::Kind::ToggleHud},
      {"로그  F2", UiAction::Kind::ToggleLog},
      {"mDNS 재등록  F5", UiAction::Kind::Readvertise},
  };
  const int per_row = compact ? 2 : 4;
  const float gap = st.ItemSpacing.x;
  const float bw = (col_w - gap * static_cast<float>(per_row - 1)) / static_cast<float>(per_row);
  const float bh = ImGui::GetFrameHeight() + 6 * s;
  for (int i = 0; i < IM_ARRAYSIZE(kButtons); ++i) {
    if (i % per_row == 0) ImGui::SetCursorPosX(x0);
    else ImGui::SameLine(0, gap);
    if (ImGui::Button(kButtons[i].label, ImVec2(bw, bh)) && on_action_) {
      UiAction a;
      a.kind = kButtons[i].kind;
      on_action_(a);
    }
  }

  // ---- Shortcuts ----
  if (!compact) {
    ImGui::Dummy(ImVec2(0, 4 * s));
    CenteredText(x0, col_w, kDim, "F11 전체 화면 · Esc 해제 · M 음소거 · Ctrl+H HW 디코딩 · Ctrl+T 항상 위");
  }
  idle_content_h_ = ImGui::GetCursorPosY() - y_start;
  ImGui::End();
}

void Overlay::DrawPanel() {
  // Adopt configuration pushed by the window thread (hotkeys, device fallbacks, the echo of our
  // own edits) unless the user is in the middle of dragging/typing.
  HudInfo hud;
  {
    std::lock_guard lock(mu_);
    if (cfg_version_ != edit_version_ && !ImGui::IsAnyItemActive()) {
      // Refill the code boxes only when the saved code itself changed (first open, config edited
      // elsewhere), so a half-typed code survives the echo of unrelated edits.
      if (cfg_in_.touch_token != edit_.touch_token || edit_version_ == 0) {
        const PairingBoxes boxes = SplitPairingCode(cfg_in_.touch_token);
        for (int i = 0; i < kPairingBoxes; ++i)
          std::snprintf(pair_buf_[i], sizeof(pair_buf_[i]), "%s", boxes[i].c_str());
      }
      edit_ = cfg_in_;
      edit_active_ = active_;
      edit_version_ = cfg_version_;
      std::snprintf(name_buf_, sizeof(name_buf_), "%s", edit_.device_name.c_str());
    }
    edit_devices_ = devices_;
    hud = hud_;
  }

  const float s = ImGui::GetStyle().FontScaleDpi;
  ImGui::SetNextWindowPos(ImVec2(24 * s, 24 * s), ImGuiCond_FirstUseEver);
  ImGui::SetNextWindowSize(ImVec2(520 * s, 0), ImGuiCond_FirstUseEver);
  ImGui::SetNextWindowBgAlpha(0.92f);
  bool open = true;
  if (!ImGui::Begin("설정  (F1)", &open, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::End();
    if (!open) panel_visible_ = false;
    return;
  }
  const float field_w = 300 * s;

  if (ImGui::BeginTabBar("tabs")) {
    // ---- Video ----
    if (ImGui::BeginTabItem("영상")) {
      ImGui::SeparatorText("송신 기기에 알리는 화면 (다음 연결부터)");
      int res_idx = -1;
      for (int i = 0; i < IM_ARRAYSIZE(kResolutions); ++i)
        if (kResolutions[i].w == edit_.display_width && kResolutions[i].h == edit_.display_height) res_idx = i;
      char custom[64], auto_label[96], auto_item[96];
      std::snprintf(custom, sizeof(custom), "%d x %d (사용자 지정)", edit_.display_width, edit_.display_height);
      if (edit_.detected_width > 0) {
        std::snprintf(auto_label, sizeof(auto_label), "자동 (%dx%d)", edit_.detected_width, edit_.detected_height);
        std::snprintf(auto_item, sizeof(auto_item), "자동 (모니터 최대 해상도: %dx%d)", edit_.detected_width,
                      edit_.detected_height);
      } else {
        std::snprintf(auto_label, sizeof(auto_label), "자동 (감지 실패, %dx%d)", edit_.display_width, edit_.display_height);
        std::snprintf(auto_item, sizeof(auto_item), "자동 (모니터 최대 해상도)");
      }
      ImGui::SetNextItemWidth(field_w);
      const char* preview = edit_.display_auto ? auto_label : (res_idx >= 0 ? kResolutions[res_idx].label : custom);
      if (ImGui::BeginCombo("해상도", preview)) {
        if (ImGui::Selectable(auto_item, edit_.display_auto)) {
          edit_.display_auto = true;
          ApplyAutoDisplay(edit_);
          Emit(UiAction::Kind::ConfigChanged);
        }
        ImGui::Separator();
        for (int i = 0; i < IM_ARRAYSIZE(kResolutions); ++i) {
          if (ImGui::Selectable(kResolutions[i].label, !edit_.display_auto && i == res_idx)) {
            edit_.display_auto = false;
            edit_.display_width = kResolutions[i].w;
            edit_.display_height = kResolutions[i].h;
            Emit(UiAction::Kind::ConfigChanged);
          }
        }
        ImGui::EndCombo();
      }
      PendingMark(edit_.display_width != edit_active_.display_width || edit_.display_height != edit_active_.display_height);

      int fps = edit_.max_fps <= 30 ? 0 : 1;
      ImGui::TextUnformatted("FPS");
      ImGui::SameLine(110 * s);
      bool fps_changed = ImGui::RadioButton("30", &fps, 0);
      ImGui::SameLine();
      fps_changed |= ImGui::RadioButton("60", &fps, 1);
      if (fps_changed) {
        edit_.max_fps = fps == 0 ? 30 : 60;
        Emit(UiAction::Kind::ConfigChanged);
      }
      PendingMark(edit_.max_fps != edit_active_.max_fps);

      if (ImGui::Checkbox("HEVC (H.265) 허용", &edit_.h265)) Emit(UiAction::Kind::ConfigChanged);
      PendingMark(edit_.h265 != edit_active_.h265);

      // MVP 5: portrait 2-in-1. With auto resolution the detected size already follows the switch
      // (the window thread re-detects on the echo), so the pending mark shows on the resolution.
      if (ImGui::Checkbox("세로 회전 자동 대응", &edit_.auto_portrait)) Emit(UiAction::Kind::ConfigChanged);
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("자동 해상도일 때 이 PC를 세로로 돌리면 세로 해상도(예: 1080x1920)로 알립니다.\n"
                          "Mac은 세로 디스플레이로 인식합니다. 끄면 세로 모니터도 가로로 알립니다.");

      ImGui::SeparatorText("이 PC의 재생 (즉시 적용)");
      if (ImGui::Checkbox("하드웨어 디코딩 (D3D11VA)   Ctrl+H", &edit_.hw_decode)) Emit(UiAction::Kind::ConfigChanged);
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("다음 키프레임부터 전환됩니다.");
      if (ImGui::Checkbox("VSync", &edit_.vsync)) Emit(UiAction::Kind::ConfigChanged);
      ImGui::SetNextItemWidth(field_w);
      if (ImGui::SliderInt("늦은 프레임 드롭 (ms)", &edit_.late_drop_ms, 10, 500)) Emit(UiAction::Kind::ConfigChanged);
      static const char* const kRotations[] = {"0° (회전 없음)", "90° (시계 방향)", "180°", "270° (반시계 방향 90°)"};
      int rot_idx = std::clamp(edit_.video_rotation / 90, 0, 3);
      ImGui::SetNextItemWidth(field_w);
      if (ImGui::Combo("화면 회전", &rot_idx, kRotations, IM_ARRAYSIZE(kRotations))) {
        edit_.video_rotation = rot_idx * 90;
        Emit(UiAction::Kind::ConfigChanged);
      }
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("받은 영상을 이 PC에서 돌려 그립니다. 연결은 유지되고 터치 좌표도 함께 맞춰집니다.");
      if (ImGui::Checkbox("가로·세로가 다른 영상을 회전해 꽉 채우기", &edit_.rotate_to_fill))
        Emit(UiAction::Kind::ConfigChanged);
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("예: 세로 화면에 가로 영상이 오면 90° 돌려 화면을 채웁니다 (내용도 옆으로 눕습니다).");
      if (hud.streaming && hud.rotation != 0)
        ImGui::TextColored(kDim, "현재 %d° 회전 중 (%s)", hud.rotation, hud.vp_rotation ? "Video Processor" : hud.vp ? "VP + 셰이더" : "셰이더");
      ImGui::EndTabItem();
    }

    // ---- Audio ----
    if (ImGui::BeginTabItem("오디오")) {
      std::string default_name;
      for (const auto& d : edit_devices_)
        if (d.is_default) default_name = d.name;
      std::string preview;
      if (edit_.audio_device_id.empty()) {
        preview = "Windows 기본 장치";
        if (!default_name.empty()) preview += " (" + default_name + ")";
      } else {
        auto it = std::find_if(edit_devices_.begin(), edit_devices_.end(),
                               [&](const audio::AudioDevice& d) { return d.id == edit_.audio_device_id; });
        preview = it != edit_devices_.end() ? it->name
                                            : (edit_.audio_device_name.empty() ? std::string("선택한 장치")
                                                                               : edit_.audio_device_name) +
                                                  " (연결 안 됨, 기본 장치 사용)";
      }
      ImGui::SetNextItemWidth(field_w + 80 * s);
      if (ImGui::BeginCombo("출력 장치", preview.c_str())) {
        std::string def_label = "Windows 기본 장치";
        if (!default_name.empty()) def_label += " (" + default_name + ")";
        if (ImGui::Selectable(def_label.c_str(), edit_.audio_device_id.empty())) {
          edit_.audio_device_id.clear();
          edit_.audio_device_name.clear();
          Emit(UiAction::Kind::ConfigChanged);
        }
        for (const auto& d : edit_devices_) {
          ImGui::PushID(d.id.c_str());
          if (ImGui::Selectable(d.name.c_str(), d.id == edit_.audio_device_id)) {
            edit_.audio_device_id = d.id;
            edit_.audio_device_name = d.name;
            Emit(UiAction::Kind::ConfigChanged);
          }
          ImGui::PopID();
        }
        ImGui::EndCombo();
      }
      ImGui::TextColored(kDim, "재생 중에도 즉시 전환됩니다 (영상 연결 유지).");
      if (ImGui::Checkbox("음소거   M", &edit_.audio_muted)) Emit(UiAction::Kind::ConfigChanged);
      ImGui::SetNextItemWidth(field_w);
      if (ImGui::SliderInt("오디오 지연 오프셋 (ms)", &edit_.audio_offset_ms, -500, 500, "%+d ms"))
        Emit(UiAction::Kind::ConfigChanged);
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("+ 는 오디오를 늦게, - 는 빠르게 재생합니다. Ctrl+클릭으로 값 입력.");
      ImGui::SetNextItemWidth(field_w);
      if (ImGui::SliderInt("A/V 공통 지연 (av_latency_ms)", &edit_.av_latency_ms, 0, 1000, "%d ms"))
        Emit(UiAction::Kind::ConfigChanged);
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("영상과 오디오에 함께 더하는 재생 지연입니다. 낮추면 반응이 빨라지고, 높이면 끊김에 강해집니다.");
      ImGui::EndTabItem();
    }

    // ---- Network / session ----
    if (ImGui::BeginTabItem("네트워크 / 세션")) {
      ImGui::SetNextItemWidth(field_w);
      ImGui::InputText("기기 표시 이름", name_buf_, sizeof(name_buf_));
      if (ImGui::IsItemDeactivatedAfterEdit()) {
        std::string n = name_buf_;
        while (!n.empty() && n.back() == ' ') n.pop_back();
        if (!n.empty() && n != edit_.device_name) {
          edit_.device_name = n;
          Emit(UiAction::Kind::ConfigChanged);
        } else {
          std::snprintf(name_buf_, sizeof(name_buf_), "%s", edit_.device_name.c_str());
        }
      }
      PendingMark(edit_.device_name != edit_active_.device_name);

      int bind_idx = 0;
      for (int i = 0; i < IM_ARRAYSIZE(kBindModes); ++i)
        if (kBindModes[i].mode == edit_.bind_mode) bind_idx = i;
      ImGui::SetNextItemWidth(field_w);
      if (ImGui::BeginCombo("바인딩 모드", kBindModes[bind_idx].label)) {
        for (int i = 0; i < IM_ARRAYSIZE(kBindModes); ++i) {
          if (ImGui::Selectable(kBindModes[i].label, i == bind_idx)) {
            edit_.bind_mode = kBindModes[i].mode;
            Emit(UiAction::Kind::ConfigChanged);
          }
        }
        ImGui::EndCombo();
      }
      if (ImGui::Checkbox("새 연결 차단", &edit_.block_new_connections)) Emit(UiAction::Kind::ConfigChanged);
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("현재 연결된 기기는 유지하고, 다른 기기의 새 연결만 거부합니다.");
      if (ImGui::Checkbox("항상 위   Ctrl+T", &edit_.always_on_top)) Emit(UiAction::Kind::ConfigChanged);
      if (ImGui::Checkbox("대기 화면 표시", &edit_.idle_screen)) Emit(UiAction::Kind::ConfigChanged);
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("미러링 영상이 없을 때 연결 방법·상태·빠른 버튼을 보여 줍니다.\n"
                          "끄면 영상이 오기 전까지 빈 화면입니다. 미러링 중 성능에는 영향이 없습니다.");
      if (ImGui::Checkbox("절전 복귀 시 앱 자동 재시작", &edit_.resume_relaunch)) Emit(UiAction::Kind::ConfigChanged);
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("덮개를 닫았다 열면 앱을 새 프로세스로 다시 시작합니다 (창 위치·전체 화면·설정 유지).\n"
                          "끄면 실행 중인 앱 안에서 서버만 다시 시작합니다.");
      if (ImGui::Checkbox("연결 중 Wi-Fi 스트리밍 모드", &edit_.wifi_streaming_mode)) Emit(UiAction::Kind::ConfigChanged);
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("미러링 연결 동안 Wi-Fi 드라이버에 미디어 스트리밍 모드를 요청합니다\n"
                          "(백그라운드 스캔·절전 감소). 연결이 끝나면 자동으로 해제되며 시스템 설정은 바꾸지 않습니다.");
      ImGui::Spacing();
      if (ImGui::Button("연결 끊기")) Emit(UiAction::Kind::Disconnect);
      ImGui::SameLine();
      if (ImGui::Button("다시 알리기 (F5)")) Emit(UiAction::Kind::Readvertise);
      ImGui::SameLine();
      if (ImGui::Button("로그 폴더 열기")) Emit(UiAction::Kind::OpenLogFolder);
      ImGui::EndTabItem();
    }

    // ---- Input control: touch / pen (MVP 4) and keyboard (MVP 6) ----
    const bool show_pairing = show_pairing_req_.exchange(false);
    if (show_pairing) pair_focus_ = pair_caret_box_ = 0, pair_focus_select_ = true;
    if (ImGui::BeginTabItem("입력 제어", nullptr, show_pairing ? ImGuiTabItemFlags_SetSelected : 0)) {
      if (ImGui::Checkbox("터치·펜으로 Mac 조작", &edit_.touch_control)) Emit(UiAction::Kind::ConfigChanged);
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("미러링 화면을 탭/드래그/펜으로 조작하면 Mac의 mac-touch-agent가 마우스 입력으로 바꿉니다.");
      // 터치 대상: "자동" + the displays mac-touch-agent reported (refreshed whenever its list
      // version changes, e.g. an HDMI monitor or the AirPlay display comes or goes).
      {
        std::string auto_label = "자동 (AirPlay 화면 우선)";
        for (const auto& d : hud.touch_displays)
          if (d.id == hud.touch_auto_display) auto_label += " → " + d.name;
        std::string current = auto_label;
        if (edit_.touch_display_id != 0) {
          current = "(연결 안 됨) " + (edit_.touch_display_name.empty() ? std::to_string(edit_.touch_display_id)
                                                                          : edit_.touch_display_name);
          for (const auto& d : hud.touch_displays)
            if (d.id == edit_.touch_display_id) current = d.label;
        }
        ImGui::SetNextItemWidth(420 * s);
        if (ImGui::BeginCombo("터치 대상", current.c_str())) {
          if (ImGui::Selectable(auto_label.c_str(), edit_.touch_display_id == 0)) {
            edit_.touch_display_id = 0;
            edit_.touch_display_name.clear();
            Emit(UiAction::Kind::ConfigChanged);
          }
          for (const auto& d : hud.touch_displays) {
            ImGui::PushID(static_cast<int>(d.id));
            if (ImGui::Selectable(d.label.c_str(), edit_.touch_display_id == d.id)) {
              edit_.touch_display_id = d.id;
              edit_.touch_display_name = d.name;
              Emit(UiAction::Kind::ConfigChanged);
            }
            ImGui::PopID();
          }
          if (hud.touch_displays.empty())
            ImGui::TextColored(kDim, "Mac 화면 목록 없음 (에이전트 연결 후 표시됩니다)");
          ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered())
          ImGui::SetTooltip("자동: 이 수신기 이름의 AirPlay 화면을 우선 조작하고, 없으면 확장 화면,\n"
                            "같은 화면 미러링이면 MacBook 화면을 조작합니다. 목록은 Mac 화면 구성이 바뀌면 갱신됩니다.");
        if (edit_.touch_display_id != 0 && hud.touch_selection_missing)
          ImGui::TextColored(kWarn, "선택한 화면이 지금 Mac에 없어 자동으로 대체 중입니다. 다시 연결되면 돌아갑니다.");
      }
      DrawPairingCode(hud, s);
      int port = edit_.touch_port;
      ImGui::SetNextItemWidth(120 * s);
      ImGui::InputInt("UDP 포트", &port, 0, 0);
      if (ImGui::IsItemDeactivatedAfterEdit() && port >= 1024 && port <= 65535 && port != edit_.touch_port) {
        edit_.touch_port = port;
        Emit(UiAction::Kind::ConfigChanged);
      }
      // ---- Keyboard (MVP 6, docs/mvp6-keyboard-design.md) ----
      ImGui::SeparatorText("키보드");
      if (ImGui::Checkbox("키보드 입력을 Mac으로 전달 (Ctrl+Alt+K)", &edit_.keyboard_control))
        Emit(UiAction::Kind::ConfigChanged);
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("미러링 영상 창에 포커스가 있을 때 누른 키를 그대로(물리 키 위치) Mac에 보냅니다.\n"
                          "한글 입력은 Mac 입력기가 처리합니다. 같은 페어링 코드·에이전트를 씁니다.");
      ImGui::BeginDisabled(!edit_.keyboard_control);
      if (ImGui::Checkbox("Ctrl ↔ Command 바꾸기", &edit_.keyboard_swap_ctrl_cmd)) Emit(UiAction::Kind::ConfigChanged);
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("켜면 Ctrl = Command (Ctrl+C/V가 Mac의 복사/붙여넣기), 끄면 Ctrl = Control. Alt는 항상 Option입니다.");
      {
        // mac_switch first (the default, 1.4.1); the others are real Mac keys (not affected by the
        // swap): pick the shortcut this Mac uses to switch.
        static const char* kHangulIds[] = {"mac_switch", "ctrl_space",   "right_command", "cmd_space",
                                           "option_space", "shift_space", "caps_lock"};
        static const char* kHangulLabels[] = {"Mac에서 직접 전환 (권장)", "Control+Space",
                                              "오른쪽 Command 한 번",     "Command+Space",
                                              "Option+Space",            "Shift+Space",
                                              "CapsLock (실험적)"};
        constexpr int kHangulCount = static_cast<int>(sizeof(kHangulIds) / sizeof(kHangulIds[0]));
        int cur = 0;
        for (int i = 0; i < kHangulCount; ++i)
          if (edit_.keyboard_hangul == kHangulIds[i]) cur = i;
        ImGui::SetNextItemWidth(260 * s);
        if (ImGui::BeginCombo("한/영 키", kHangulLabels[cur])) {
          for (int i = 0; i < kHangulCount; ++i) {
            if (ImGui::Selectable(kHangulLabels[i], i == cur) && i != cur) {
              edit_.keyboard_hangul = kHangulIds[i];
              Emit(UiAction::Kind::ConfigChanged);
            }
          }
          ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
          ImGui::SetTooltip("Mac에서 평소 한/영을 바꾸는 키와 같은 것을 고르세요 (실제 Mac 키로 보냅니다).\n"
                            "Control+Space: 시스템 설정 > 키보드 > 단축키 > 입력 소스 \"이전 입력 소스 선택\"\n"
                            "오른쪽 Command: 오른쪽 Command로 한/영을 바꾸는 Mac 앱을 쓰는 경우\n"
                            "  (Karabiner-Elements처럼 HID 단계에서 동작하는 앱은 합성 키를 못 볼 수 있음)\n"
                            "CapsLock: macOS가 합성 CapsLock으로는 입력 소스를 바꾸지 않을 수 있습니다\n"
                            "Mac에서 직접 전환: MacTouchAgent가 한국어 <-> 영문 입력 소스를 직접 바꿉니다 (단축키와 무관)");
      }
      if (ImGui::Checkbox("오른쪽 Alt도 한/영 키로 사용", &edit_.keyboard_right_alt_hangul))
        Emit(UiAction::Kind::ConfigChanged);
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("끄면 오른쪽 Alt = 오른쪽 Option입니다. 별도의 한/영 키는 항상 한/영입니다.\n"
                          "LG 그램처럼 한/영 키가 오른쪽 Alt 자리에 있으면 켜 두세요.");
      ImGui::EndDisabled();
      if (edit_.keyboard_control && !hud.keyboard_status.empty())
        ImGui::TextColored(hud.keyboard_ok ? kOk : kWarn, "%s", hud.keyboard_status.c_str());
      ImGui::TextColored(kDim, "전달 중 예약 키: F1 설정 · F11 전체 화면 · Ctrl+Alt+K 전달 켜기/끄기\n"
                               "Win 키·Alt+Tab·Ctrl+Alt+Del은 Windows에 남습니다. 창을 떠나면 눌린 키는 모두 놓입니다.");

      ImGui::SeparatorText("터치 제스처");
      ImGui::TextColored(kDim, "탭 = 클릭 · 두 번 탭 = 더블클릭 · 끌기 = 드래그\n"
                               "길게 누르기(0.5초) = 오른쪽 클릭 · 두 손가락 = 스크롤\n"
                               "펜: 호버 = 커서 이동 · 펜촉 = 클릭/드래그 · 사이드 버튼 = 오른쪽 클릭");
      ImGui::TextColored(kDim, "설정 창(F1)이 열려 있는 동안에는 터치와 키보드가 Mac으로 전달되지 않습니다.");
      ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
  }

  ImGui::Separator();
  if (NeedsServerRestart(edit_, edit_active_)) {
    ImGui::TextColored(kWarn, "\"재연결 필요\" 항목은 다음 미러링 연결부터 적용됩니다.");
    if (ImGui::Button("지금 적용 (현재 연결이 끊깁니다)")) Emit(UiAction::Kind::ApplyRestart);
  } else {
    ImGui::TextColored(kOk, "모든 설정이 적용되어 있습니다.");
  }
  ImGui::TextColored(kDim, "변경 사항은 config.json에 자동 저장됩니다.   F1 닫기 · F3 HUD");
  ImGui::End();
  if (!open) panel_visible_ = false;
}

namespace {

// State shared with one pairing box's InputText callbacks for the current frame.
struct PairBoxCtx {
  PairingBoxes* boxes;
  int box;
  std::string paste;     // clipboard text when Ctrl+V / Shift+Insert was pressed in this box, else ""
  int* caret_box;        // Overlay::pair_caret_box_
  bool caret_select;     // select all (moved forward) or caret at the end (moved back)
  int focus = -1;        // box to focus next (ApplyPairingBoxEdit)
  bool edited = false;
};

int PairBoxCallback(ImGuiInputTextCallbackData* d) {
  auto* c = static_cast<PairBoxCtx*>(d->UserData);
  switch (d->EventFlag) {
    case ImGuiInputTextFlags_CallbackCharFilter:  // typed and pasted characters alike
      if (!IsPairingSymbol(d->EventChar)) return 1;
      if (d->EventChar >= 'a' && d->EventChar <= 'z') d->EventChar -= 'a' - 'A';
      return 0;
    case ImGuiInputTextFlags_CallbackEdit: {
      // A whole code pasted into a box that already had symbols: the pasted code wins (c->paste).
      const std::string_view text(d->Buf, static_cast<std::size_t>(d->BufTextLen));
      c->focus = ApplyPairingBoxEdit(*c->boxes, c->box, text, c->paste);
      const std::string& mine = (*c->boxes)[c->box];
      if (mine != std::string_view(d->Buf, static_cast<std::size_t>(d->BufTextLen))) {
        d->DeleteChars(0, d->BufTextLen);
        d->InsertChars(0, mine.c_str());
      }
      c->edited = true;
      return 0;
    }
    case ImGuiInputTextFlags_CallbackAlways:  // first active frame after a programmatic focus move
      if (*c->caret_box == c->box) {
        if (c->caret_select) d->SelectAll();
        else d->CursorPos = d->SelectionStart = d->SelectionEnd = d->BufTextLen;
        *c->caret_box = -1;
      }
      return 0;
    default: return 0;
  }
}

}  // namespace

// Saved as soon as the boxes hold a whole code (or are all cleared), like the old single field,
// so closing F1 right after typing still applies it. "페어링" / Enter also switch touch control on
// and ask for an immediate Ping (UiAction::PairTouch).
void Overlay::CommitPairingBoxes(bool pair_now) {
  PairingBoxes boxes;
  for (int i = 0; i < kPairingBoxes; ++i) boxes[i] = pair_buf_[i];
  const bool complete = PairingComplete(boxes);
  if (pair_now) {
    if (!complete) return;
    edit_.touch_token = JoinPairingCode(boxes);
    edit_.touch_control = true;
    pair_started_ns_ = sync::MediaClock::NowNs();
    Emit(UiAction::Kind::PairTouch);
    return;
  }
  if (!complete && !PairingEmpty(boxes)) return;  // half-typed: keep the saved code for now
  const std::string code = complete ? JoinPairingCode(boxes) : std::string();
  if (code == edit_.touch_token) return;
  edit_.touch_token = code;
  Emit(UiAction::Kind::ConfigChanged);
}

void Overlay::DrawPairingCode(const HudInfo& hud, float s) {
  ImGuiIO& io = ImGui::GetIO();
  PairingBoxes boxes;
  for (int i = 0; i < kPairingBoxes; ++i) boxes[i] = pair_buf_[i];

  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted("페어링 코드");
  ImGui::SameLine(0, 10 * s);
  const ImGuiStyle& st = ImGui::GetStyle();
  const float box_w = ImGui::CalcTextSize("WWWW").x + st.FramePadding.x * 2 + 6 * s;
  ImGuiInputTextFlags flags = ImGuiInputTextFlags_CharsUppercase | ImGuiInputTextFlags_CallbackCharFilter |
                              ImGuiInputTextFlags_CallbackEdit | ImGuiInputTextFlags_CallbackAlways |
                              ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll;
  if (!show_token_) flags |= ImGuiInputTextFlags_Password;
  bool enter = false, edited = false;
  const int prev_active = pair_active_box_;
  pair_active_box_ = -1;
  for (int i = 0; i < kPairingBoxes; ++i) {
    if (i > 0) {
      ImGui::SameLine(0, 4 * s);
      ImGui::TextColored(kDim, "-");
      ImGui::SameLine(0, 4 * s);
    }
    ImGui::PushID(i);
    if (pair_focus_ == i) {
      ImGui::SetKeyboardFocusHere();
      pair_focus_ = -1;
    }
    PairBoxCtx ctx{&boxes, i, {}, &pair_caret_box_, pair_focus_select_};
    const bool was_empty = boxes[i].empty();
    // Ctrl+V / Shift+Insert in this box: remember the clipboard so a whole code replaces the box text.
    if (prev_active == i &&
        ((io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V, false)) ||
         (io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Insert, false)))) {
      if (const char* clip = ImGui::GetClipboardText()) ctx.paste = clip;
    }
    ImGui::SetNextItemWidth(box_w);
    if (ImGui::InputText("##code", pair_buf_[i], sizeof(pair_buf_[i]), flags, PairBoxCallback, &ctx)) enter = true;
    const bool active = ImGui::IsItemActive();
    if (active) pair_active_box_ = i;
    if (ImGui::IsItemHovered() && !active)
      ImGui::SetTooltip("Mac 메뉴 막대의 MacTouchAgent > 페어링 코드 (클릭하면 복사됨)\n"
                        "XXXX-XXXX-XXXX를 통째로 붙여넣어도(Ctrl+V) 세 칸에 나뉘어 들어갑니다.");
    ImGui::PopID();
    if (ctx.edited) {
      edited = true;
      // The callback may have filled the following boxes (overflow, paste): mirror them now.
      for (int j = 0; j < kPairingBoxes; ++j)
        if (j != i) std::snprintf(pair_buf_[j], sizeof(pair_buf_[j]), "%s", boxes[j].c_str());
      if (ctx.focus >= 0 && ctx.focus != i) {
        pair_focus_ = pair_caret_box_ = ctx.focus;
        pair_focus_select_ = true;
      }
    } else if (active && was_empty && ImGui::IsKeyPressed(ImGuiKey_Backspace)) {
      const int prev = ApplyPairingBackspace(boxes, i);
      if (prev >= 0) {
        std::snprintf(pair_buf_[prev], sizeof(pair_buf_[prev]), "%s", boxes[prev].c_str());
        pair_focus_ = pair_caret_box_ = prev;
        pair_focus_select_ = false;
        edited = true;
      }
    }
  }
  if (edited) CommitPairingBoxes(false);

  const bool complete = PairingComplete(boxes);
  ImGui::SameLine(0, 10 * s);
  ImGui::BeginDisabled(!complete);
  if (ImGui::Button("페어링") || (enter && complete)) CommitPairingBoxes(true);
  ImGui::EndDisabled();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    ImGui::SetTooltip(complete ? "코드를 저장하고 바로 Mac 에이전트에 연결을 확인합니다 (Enter)"
                               : "12글자를 모두 입력하면 누를 수 있습니다");
  ImGui::SameLine();
  ImGui::Checkbox("표시", &show_token_);

  // Status right under the code, refreshed quickly after "페어링" (the app polls every 150 ms).
  const std::int64_t since = pair_started_ns_ ? sync::MediaClock::NowNs() - pair_started_ns_ : INT64_MAX;
  if (!edit_.touch_control && !edit_.keyboard_control) {
    ImGui::TextColored(kDim, "꺼짐 (화면 터치는 Windows 기본 동작) - 페어링을 누르면 켜집니다");
  } else if (!hud.touch_connected && since < 3'000'000'000LL) {
    ImGui::TextColored(kAccent, "Mac 에이전트 응답 확인 중...");
  } else {
    ImGui::TextColored(hud.touch_connected && !hud.touch_paused ? kOk : kWarn, "%s", hud.touch_status.c_str());
    if (!hud.touch_connected && since < 30'000'000'000LL)
      ImGui::TextColored(kDim, "응답이 없으면: Mac에서 MacTouchAgent 실행 여부, 코드(새로 발급했는지),\n"
                               "미러링 연결 상태, 두 기기가 같은 네트워크인지 확인하세요.");
  }
}

}  // namespace mar::ui
