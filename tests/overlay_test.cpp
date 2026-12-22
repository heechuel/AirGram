// Renders the settings panel and the HUD into an offscreen texture on a WARP (software) D3D11 device
// and checks that the overlay initializes, loads the Korean font, draws something, emits actions
// from the render thread side and shuts down cleanly.
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <cstdio>
#include <cstdlib>
#include <utility>
#include <vector>

#include "ui/overlay.h"

using Microsoft::WRL::ComPtr;

int main() {
  int failures = 0;
  auto check = [&](bool c, const char* what) {
    if (!c) {
      std::fprintf(stderr, "FAIL: %s\n", what);
      ++failures;
    }
  };

  ComPtr<ID3D11Device> dev;
  ComPtr<ID3D11DeviceContext> ctx;
  HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                                 D3D11_SDK_VERSION, &dev, nullptr, &ctx);
  if (FAILED(hr)) {
    std::fprintf(stderr, "WARP device unavailable (0x%08lx); skipping\n", static_cast<unsigned long>(hr));
    return EXIT_SUCCESS;
  }
  constexpr int W = 1280, H = 720;
  D3D11_TEXTURE2D_DESC td{};
  td.Width = W;
  td.Height = H;
  td.MipLevels = 1;
  td.ArraySize = 1;
  td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  td.SampleDesc.Count = 1;
  td.BindFlags = D3D11_BIND_RENDER_TARGET;
  ComPtr<ID3D11Texture2D> rt;
  ComPtr<ID3D11RenderTargetView> rtv;
  check(SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &rt)) && SUCCEEDED(dev->CreateRenderTargetView(rt.Get(), nullptr, &rtv)),
        "render target");

  mar::ui::Overlay ov;
  int actions = 0;
  ov.Configure(nullptr, [&](const mar::ui::UiAction&) { ++actions; }, [] {});
  check(!ov.OverlayVisible(), "hidden by default");
  mar::Config cfg;
  cfg.device_name = "테스트 수신기";
  mar::Config active = cfg;
  active.display_width = 1280;  // differs -> "재연결 필요" row is drawn
  ov.SetConfig(cfg, active);
  ov.SetAudioDevices({{"id-1", "스피커(Realtek(R) Audio)", true}, {"id-2", "헤드폰(USB)", false}});
  mar::ui::HudInfo hud;
  hud.streaming = true;
  hud.width = 1920;
  hud.height = 1080;
  hud.hw = hud.vp = true;
  hud.fps = 60;
  hud.audio_active = true;
  hud.audio_device = "스피커(Realtek(R) Audio)";
  ov.SetHud(hud);
  ov.SetHudVisible(true);
  ov.SetPanelVisible(true);
  check(ov.OverlayVisible() && ov.OverlayInteractive(), "visible + interactive");

  const float clear[4] = {0, 0, 0, 1};
  for (int i = 0; i < 3; ++i) {  // first frame builds the font atlas; later frames reuse it
    ctx->ClearRenderTargetView(rtv.Get(), clear);
    ov.OverlayRender(dev.Get(), ctx.Get(), rtv.Get(), W, H, false);
  }
  check(!ov.loaded_font().empty(), "malgun.ttf loaded");
  std::printf("font: %s\n", ov.loaded_font().empty() ? "(default)" : ov.loaded_font().c_str());

  // Read back and count non-black pixels (panel at top-left, HUD at top-right).
  td.BindFlags = 0;
  td.Usage = D3D11_USAGE_STAGING;
  td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ComPtr<ID3D11Texture2D> staging;
  dev->CreateTexture2D(&td, nullptr, &staging);
  ctx->CopyResource(staging.Get(), rt.Get());
  D3D11_MAPPED_SUBRESOURCE m{};
  long lit_left = 0, lit_right = 0;
  if (SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) {
    for (int y = 0; y < H / 2; ++y) {
      const auto* row = static_cast<const std::uint8_t*>(m.pData) + static_cast<size_t>(y) * m.RowPitch;
      for (int x = 0; x < W; ++x) {
        const std::uint8_t* p = row + x * 4;
        if (p[0] + p[1] + p[2] > 30) (x < W / 2 ? lit_left : lit_right)++;
      }
    }
    ctx->Unmap(staging.Get(), 0);
  }
  std::printf("lit pixels: panel side %ld, HUD side %ld\n", lit_left, lit_right);
  check(lit_left > 10000, "panel drawn");
  check(lit_right > 1000, "HUD drawn");

  // Simulated click outside any widget: no action; queued input is consumed without crashing.
  ov.OnWindowMessage(nullptr, WM_MOUSEMOVE, 0, MAKELPARAM(1200, 700));
  ov.OnWindowMessage(nullptr, WM_LBUTTONDOWN, 0, MAKELPARAM(1200, 700));
  ov.OnWindowMessage(nullptr, WM_LBUTTONUP, 0, MAKELPARAM(1200, 700));
  ov.OverlayRender(dev.Get(), ctx.Get(), rtv.Get(), W, H, false);
  check(actions == 0, "no action without a widget hit");

  ov.SetPanelVisible(false);
  ov.SetHudVisible(false);
  check(!ov.OverlayVisible(), "hidden again");
  ov.OverlayShutdown();

  // A PC without Korean fonts (e.g. trimmed English Windows): no crash, built-in font, still drawn.
  {
    mar::ui::Overlay bare;
    bare.Configure(nullptr, [](const mar::ui::UiAction&) {}, [] {});
    bare.SetFontCandidates({L"C:\\does-not-exist\\malgun.ttf", L"C:\\does-not-exist\\gulim.ttc"});
    mar::Config c2;
    c2.device_name = "한글 이름";
    c2.detected_width = 1920;
    c2.detected_height = 1080;
    bare.SetConfig(c2, c2);
    bare.SetHud(hud);
    bare.SetHudVisible(true);
    bare.SetPanelVisible(true);
    for (int i = 0; i < 2; ++i) {
      ctx->ClearRenderTargetView(rtv.Get(), clear);
      bare.OverlayRender(dev.Get(), ctx.Get(), rtv.Get(), W, H, false);
    }
    check(bare.loaded_font().empty(), "fallback to the built-in font");
    ctx->CopyResource(staging.Get(), rt.Get());
    long lit = 0;
    if (SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) {
      for (int y = 0; y < H / 2; ++y) {
        const auto* row = static_cast<const std::uint8_t*>(m.pData) + static_cast<size_t>(y) * m.RowPitch;
        for (int x = 0; x < W; ++x) lit += (row[x * 4] + row[x * 4 + 1] + row[x * 4 + 2] > 30) ? 1 : 0;
      }
      ctx->Unmap(staging.Get(), 0);
    }
    std::printf("fallback font: lit pixels %ld\n", lit);
    check(lit > 10000, "panel drawn with the built-in font");
    bare.OverlayShutdown();
  }

  // ---- Idle (home) screen model ----
  {
    using Tone = mar::ui::HomeModel::Tone;
    mar::ui::HudInfo h;
    h.device_name = "LG-gram";
    h.adv_auto = true;
    h.adv_width = 1920;
    h.adv_height = 1080;
    h.adv_fps = 60;
    h.interfaces = {{"Wi-Fi", "192.168.0.7", "NX-AC1300"}, {"유선", "192.168.1.20", ""}};
    auto hm = mar::ui::BuildHomeModel(h);
    check(hm.badge == "AirPlay 연결 대기 중" && hm.badge_tone == Tone::Ok, "home: waiting");
    check(hm.device_name == "LG-gram" && hm.connect_hint.find("\"LG-gram\"") != std::string::npos, "home: names receiver");
    check(hm.resolution == "자동 1920x1080 · 60fps · H.264", "home: resolution line");
    check(hm.network.size() == 2 && hm.network[0] == "Wi-Fi  192.168.0.7  ·  NX-AC1300" && hm.network[1] == "유선  192.168.1.20",
          "home: network lines");
    check(hm.touch_tone == Tone::Muted && hm.touch.find("꺼짐") == 0, "home: touch off");

    h.blocking = true;
    check(mar::ui::BuildHomeModel(h).badge == "새 연결 차단 중", "home: blocking");
    h.connecting = true;
    h.client_ip = "192.168.0.12";
    hm = mar::ui::BuildHomeModel(h);
    check(hm.badge == "연결 중 · 192.168.0.12" && hm.badge_tone == Tone::Info, "home: connecting beats blocking");
    h.connecting = false;
    h.blocking = false;
    h.interfaces.clear();
    check(mar::ui::BuildHomeModel(h).badge_tone == Tone::Warn && mar::ui::BuildHomeModel(h).network.empty(),
          "home: no network");
    h.server_restarting = true;
    check(mar::ui::BuildHomeModel(h).badge == "AirPlay 서버 준비 중", "home: restarting");
    h.suspended = true;
    check(mar::ui::BuildHomeModel(h).badge_tone == Tone::Muted && mar::ui::BuildHomeModel(h).badge.find("절전") == 0,
          "home: suspended beats restarting");
    h.server_failed = true;
    check(mar::ui::BuildHomeModel(h).badge_tone == Tone::Error, "home: server failure first");

    mar::ui::HudInfo t;
    t.touch_enabled = true;
    check(mar::ui::BuildHomeModel(t).touch_tone == Tone::Muted, "home: touch on, no session");
    t.connecting = true;
    t.touch_status = "에이전트 응답 없음 (192.168.0.12, UDP 47800)";
    check(mar::ui::BuildHomeModel(t).touch_tone == Tone::Warn && mar::ui::BuildHomeModel(t).touch == t.touch_status,
          "home: agent silent");
    t.touch_connected = true;
    t.touch_status = "연결됨 · 3 ms · 192.168.0.12 · 대상 화면 1920x1080 pt";
    check(mar::ui::BuildHomeModel(t).touch_tone == Tone::Ok, "home: agent connected");
    t.touch_paused = true;
    check(mar::ui::BuildHomeModel(t).touch_tone == Tone::Warn &&
              mar::ui::BuildHomeModel(t).touch.find("일시정지") != std::string::npos,
          "home: paused on the Mac");
    // MVP 6 keyboard row.
    check(mar::ui::BuildHomeModel(t).keyboard_tone == Tone::Muted &&
              mar::ui::BuildHomeModel(t).keyboard.find("Ctrl+Alt+K") != std::string::npos,
          "home: keyboard off names Ctrl+Alt+K");
    t.keyboard_enabled = true;
    t.keyboard_ok = true;
    t.keyboard_status = "Mac으로 전달 중";
    check(mar::ui::BuildHomeModel(t).keyboard_tone == Tone::Ok && mar::ui::BuildHomeModel(t).keyboard == t.keyboard_status,
          "home: keyboard forwarding");
    t.keyboard_ok = false;
    check(mar::ui::BuildHomeModel(t).keyboard_tone == Tone::Warn, "home: keyboard blocked while connected");
    check(mar::ui::BuildHomeModel(mar::ui::HudInfo{}).device_name == "이 PC", "home: empty name fallback");
  }

  // ---- MVP 5 notice bar over the video: drawn on video frames, clickable, takes only its area ----
  {
    mar::ui::Overlay nb;
    std::vector<mar::ui::UiAction::Kind> got;
    nb.Configure(nullptr, [&](const mar::ui::UiAction& a) { got.push_back(a.kind); }, [] {});
    mar::ui::HudInfo h;
    h.streaming = h.picture = true;
    nb.SetHud(h);
    check(!nb.notice_shown() && !nb.OverlayVisible(), "notice: hidden without text");
    h.notice = "화면이 세로로 바뀌었습니다. 다시 연결하면 Mac이 세로 디스플레이(1080x1920)로 인식합니다.";
    h.notice_button = "세로로 다시 연결";
    nb.SetHud(h);
    check(nb.notice_shown() && nb.OverlayVisible(), "notice: visible, so drawn on video frames");
    for (int i = 0; i < 2; ++i) {
      ctx->ClearRenderTargetView(rtv.Get(), clear);
      nb.OverlayRender(dev.Get(), ctx.Get(), rtv.Get(), W, H, false);
    }
    check(nb.NoticeContains(W / 2, 40) && !nb.NoticeContains(W / 2, H / 2) && !nb.NoticeContains(5, H - 5),
          "notice: hit test covers the bar at the top only");
    // Click along the bar until a button answers (the action button comes first).
    bool clicked = false;
    for (int y = 20; y < 200 && !clicked; y += 4) {
      for (int x = W / 2 - 300; x <= W / 2 + 300 && !clicked; x += 20) {
        if (!nb.NoticeContains(x, y)) continue;
        nb.OnWindowMessage(nullptr, WM_MOUSEMOVE, 0, MAKELPARAM(x, y));
        nb.OverlayRender(dev.Get(), ctx.Get(), rtv.Get(), W, H, false);
        nb.OnWindowMessage(nullptr, WM_LBUTTONDOWN, 0, MAKELPARAM(x, y));
        nb.OverlayRender(dev.Get(), ctx.Get(), rtv.Get(), W, H, false);
        nb.OnWindowMessage(nullptr, WM_LBUTTONUP, 0, MAKELPARAM(x, y));
        nb.OverlayRender(dev.Get(), ctx.Get(), rtv.Get(), W, H, false);
        clicked = !got.empty();
      }
    }
    check(clicked && (got[0] == mar::ui::UiAction::Kind::NoticeAction || got[0] == mar::ui::UiAction::Kind::NoticeDismiss),
          "notice: a button emits NoticeAction / NoticeDismiss");
    check(!nb.OnWindowMessage(nullptr, WM_KEYDOWN, VK_SPACE, 0), "notice: keys stay shortcuts");
    h.notice.clear();
    nb.SetHud(h);
    nb.OverlayRender(dev.Get(), ctx.Get(), rtv.Get(), W, H, false);
    check(!nb.notice_shown() && !nb.NoticeContains(W / 2, 40), "notice: cleared");
  }

  // ---- Idle screen rendering: drawn only on the idle path, clickable, hidden by video ----
  {
    mar::ui::Overlay idle;
    std::vector<mar::ui::UiAction::Kind> got;
    idle.Configure(nullptr, [&](const mar::ui::UiAction& a) { got.push_back(a.kind); }, [] {});
    check(idle.OverlayIdleScreen() && !idle.OverlayVisible(), "idle screen on by default, panel/HUD hidden");
    mar::ui::HudInfo h;
    h.device_name = "테스트 수신기";
    h.adv_width = 1920;
    h.adv_height = 1080;
    h.adv_fps = 60;
    h.interfaces = {{"Wi-Fi", "192.168.0.7", "Intel(R) Wi-Fi 6E AX211"}};
    idle.SetHud(h);
    auto lit_in = [&](int x0, int y0, int x1, int y1) {
      ctx->CopyResource(staging.Get(), rt.Get());
      long lit = 0;
      D3D11_MAPPED_SUBRESOURCE mm{};
      if (SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mm))) {
        for (int y = y0; y < y1; ++y) {
          const auto* row = static_cast<const std::uint8_t*>(mm.pData) + static_cast<size_t>(y) * mm.RowPitch;
          for (int x = x0; x < x1; ++x) lit += (row[x * 4] + row[x * 4 + 1] + row[x * 4 + 2] > 120) ? 1 : 0;
        }
        ctx->Unmap(staging.Get(), 0);
      }
      return lit;
    };
    // Video frame (idle=false) with nothing else shown: the overlay draws nothing.
    ctx->ClearRenderTargetView(rtv.Get(), clear);
    idle.OverlayRender(dev.Get(), ctx.Get(), rtv.Get(), W, H, false);
    check(lit_in(0, 0, W, H) == 0 && !idle.idle_screen_shown(), "no idle screen on a video frame");
    // Idle path: two frames (the second is centred with the measured height).
    for (int i = 0; i < 2; ++i) {
      ctx->ClearRenderTargetView(rtv.Get(), clear);
      idle.OverlayRender(dev.Get(), ctx.Get(), rtv.Get(), W, H, true);
    }
    const long centre = lit_in(W / 4, H / 4, 3 * W / 4, 3 * H / 4);
    std::printf("idle screen: lit pixels in the centre %ld\n", centre);
    check(centre > 3000 && idle.idle_screen_shown(), "idle screen drawn in the centre");

    // Keys are not taken while only the idle screen is shown (they stay window shortcuts).
    check(!idle.OnWindowMessage(nullptr, WM_KEYDOWN, VK_SPACE, 0), "idle screen: keys not consumed");

    // Click across the lower half until a quick button answers.
    bool clicked = false;
    for (int y = H / 2; y < H - 10 && !clicked; y += 6) {
      for (int x = W / 2 - 280; x <= W / 2 + 280 && !clicked; x += 140) {
        idle.OnWindowMessage(nullptr, WM_MOUSEMOVE, 0, MAKELPARAM(x, y));
        idle.OverlayRender(dev.Get(), ctx.Get(), rtv.Get(), W, H, true);
        idle.OnWindowMessage(nullptr, WM_LBUTTONDOWN, 0, MAKELPARAM(x, y));
        idle.OverlayRender(dev.Get(), ctx.Get(), rtv.Get(), W, H, true);
        idle.OnWindowMessage(nullptr, WM_LBUTTONUP, 0, MAKELPARAM(x, y));
        idle.OverlayRender(dev.Get(), ctx.Get(), rtv.Get(), W, H, true);
        clicked = !got.empty();
      }
    }
    check(clicked, "idle screen quick button emits an action");
    if (clicked) {
      using K = mar::ui::UiAction::Kind;
      check(got[0] == K::OpenSettings || got[0] == K::ToggleHud || got[0] == K::ToggleLog || got[0] == K::Readvertise,
            "quick button action kind");
    }

    // Video replaces the idle screen: input stops being taken.
    idle.OverlayIdleHidden();
    check(!idle.idle_screen_shown(), "hidden by the first video frame");
    check(!idle.OnWindowMessage(nullptr, WM_MOUSEMOVE, 0, MAKELPARAM(10, 10)), "mouse ignored without UI");

    // A small window: no crash, still drawn.
    ctx->ClearRenderTargetView(rtv.Get(), clear);
    idle.OverlayRender(dev.Get(), ctx.Get(), rtv.Get(), 640, 360, true);
    idle.OverlayRender(dev.Get(), ctx.Get(), rtv.Get(), 640, 360, true);
    check(lit_in(0, 0, 640, 360) > 1000, "idle screen drawn in a small window");

    // Disabled in the settings: nothing on the idle path.
    idle.SetIdleScreenEnabled(false);
    check(!idle.OverlayIdleScreen(), "idle screen disabled");
    ctx->ClearRenderTargetView(rtv.Get(), clear);
    idle.OverlayRender(dev.Get(), ctx.Get(), rtv.Get(), W, H, true);
    check(lit_in(0, 0, W, H) == 0, "disabled idle screen draws nothing");
    idle.OverlayShutdown();
  }

  // F1 > 터치 / 펜: three pairing boxes driven by real key / char messages. Typing moves on box by
  // box, Backspace on an empty box goes back, a whole code is saved (ConfigChanged), Enter = "페어링"
  // (PairTouch with touch control switched on).
  {
    mar::ui::Overlay pv;
    std::vector<mar::ui::UiAction> got;
    pv.Configure(nullptr, [&](const mar::ui::UiAction& a) { got.push_back(a); }, [] {});
    mar::Config pc;
    pc.touch_control = false;
    pv.SetConfig(pc, pc);
    pv.SetPanelVisible(true);
    auto frame = [&] {
      ctx->ClearRenderTargetView(rtv.Get(), clear);
      pv.OverlayRender(dev.Get(), ctx.Get(), rtv.Get(), W, H, false);
    };
    auto frames = [&](int n) {
      for (int i = 0; i < n; ++i) frame();
    };
    auto type = [&](const char* text) {
      for (const char* p = text; *p; ++p) {
        pv.OnWindowMessage(nullptr, WM_CHAR, static_cast<WPARAM>(static_cast<unsigned char>(*p)), 0);
        frames(2);
      }
    };
    auto key = [&](WPARAM vk) {
      pv.OnWindowMessage(nullptr, WM_KEYDOWN, vk, 0);
      frames(2);
      pv.OnWindowMessage(nullptr, WM_KEYUP, vk, 0);
      frames(2);
    };
    auto last_code = [&](mar::ui::UiAction::Kind k) {
      for (auto it = got.rbegin(); it != got.rend(); ++it)
        if (it->kind == k) return it->cfg.touch_token;
      return std::string("<none>");
    };
    frames(3);
    pv.ShowPairingCode();
    frames(4);  // tab selected, then the first box takes the keyboard
    type("ab-c d");  // hyphen and space refused, lower case upper-cased
    type("efgh");    // "d" filled box 1, so these go to box 2
    check(got.empty(), "pairing: nothing saved while incomplete");
    type("jk");
    key(VK_BACK);  // box 3 "JK" -> "J"
    key(VK_BACK);  // -> ""
    key(VK_BACK);  // empty: back to box 2, its last symbol removed ("EFG")
    type("hjkmn");  // "H" completes box 2, "JKMN" box 3
    check(last_code(mar::ui::UiAction::Kind::ConfigChanged) == "ABCD-EFGH-JKMN", "pairing: complete code saved");
    check(!got.empty() && !got.back().cfg.touch_control, "pairing: typing does not switch touch control on");
    key(VK_RETURN);
    check(last_code(mar::ui::UiAction::Kind::PairTouch) == "ABCD-EFGH-JKMN", "pairing: Enter = 페어링");
    check(!got.empty() && got.back().kind == mar::ui::UiAction::Kind::PairTouch && got.back().cfg.touch_control,
          "pairing: 페어링 switches touch control on");
    if (failures) {
      for (const auto& a : got)
        std::fprintf(stderr, "  action %d code \"%s\"\n", static_cast<int>(a.kind), a.cfg.touch_token.c_str());
    }
    pv.OverlayShutdown();
  }

  if (!failures) std::puts("overlay_test: all checks passed");
  return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
