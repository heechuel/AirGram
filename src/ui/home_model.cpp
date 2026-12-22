// Text and state of the idle (home) screen, derived from HudInfo. No ImGui here: unit tested in
// overlay_test (docs/mvp4-phase2-ui-design.md 3.2).
#include "ui/overlay.h"

namespace mar::ui {

HomeModel BuildHomeModel(const HudInfo& h) {
  using Tone = HomeModel::Tone;
  HomeModel m;
  m.device_name = h.device_name.empty() ? std::string("이 PC") : h.device_name;

  // Badge, most important condition first.
  if (h.server_failed) {
    m.badge_tone = Tone::Error;
    m.badge = "AirPlay 서버를 시작하지 못했습니다 (F2 로그 확인)";
  } else if (h.suspended) {
    m.badge_tone = Tone::Muted;
    m.badge = "절전 복귀 중 · 네트워크 대기";
  } else if (h.server_restarting) {
    m.badge_tone = Tone::Muted;
    m.badge = "AirPlay 서버 준비 중";
  } else if (h.interfaces.empty()) {
    m.badge_tone = Tone::Warn;
    m.badge = "네트워크 연결 없음 · 광고 대기";
  } else if (h.connecting) {
    m.badge_tone = Tone::Info;
    m.badge = h.client_ip.empty() ? "연결 중 · 화면을 기다리는 중" : "연결 중 · " + h.client_ip;
  } else if (h.blocking) {
    m.badge_tone = Tone::Warn;
    m.badge = "새 연결 차단 중";
  } else {
    m.badge_tone = Tone::Ok;
    m.badge = "AirPlay 연결 대기 중";
  }

  m.connect_hint = "목록에서 \"" + m.device_name + "\" 선택";

  if (h.adv_width > 0 && h.adv_height > 0) {
    m.resolution = (h.adv_auto ? "자동 " : "") + std::to_string(h.adv_width) + "x" + std::to_string(h.adv_height);
    if (h.adv_fps > 0) m.resolution += " · " + std::to_string(h.adv_fps) + "fps";
    m.resolution += h.adv_h265 ? " · HEVC 허용" : " · H.264";
  } else {
    m.resolution = "-";
  }

  for (const auto& ni : h.interfaces) {
    std::string line = ni.kind.empty() ? std::string("네트워크") : ni.kind;
    line += "  " + (ni.ipv4.empty() ? std::string("(IPv4 없음)") : ni.ipv4);
    if (!ni.description.empty()) line += "  ·  " + ni.description;
    m.network.push_back(std::move(line));
  }

  if (!h.touch_enabled) {
    m.touch_tone = Tone::Muted;
    m.touch = "꺼짐 · F1 > 입력 제어에서 켤 수 있습니다";
  } else if (h.touch_connected && h.touch_paused) {
    m.touch_tone = Tone::Warn;
    m.touch = "Mac에서 일시정지됨 (메뉴 막대 MacTouchAgent에서 재개)";
  } else if (h.touch_connected) {
    m.touch_tone = Tone::Ok;
    m.touch = h.touch_status;
  } else if (!h.connecting) {
    m.touch_tone = Tone::Muted;
    m.touch = "켜짐 · 미러링이 연결되면 Mac 에이전트에 연결합니다";
  } else {
    m.touch_tone = Tone::Warn;
    m.touch = h.touch_status.empty() ? std::string("에이전트 응답 대기 중") : h.touch_status;
  }

  if (!h.keyboard_enabled) {
    m.keyboard_tone = Tone::Muted;
    m.keyboard = "꺼짐 · Ctrl+Alt+K 또는 F1 > 입력 제어";
  } else {
    m.keyboard_tone = h.keyboard_ok ? Tone::Ok : (h.connecting || h.touch_connected ? Tone::Warn : Tone::Muted);
    m.keyboard = h.keyboard_status;
  }
  return m;
}

}  // namespace mar::ui
