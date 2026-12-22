#include "common/display.h"

#include <algorithm>

namespace mar {

DisplayMode QueryMonitorMode(HMONITOR monitor) {
  DisplayMode m;
  MONITORINFOEXW mi{};
  mi.cbSize = sizeof(mi);
  if (!monitor || !GetMonitorInfoW(monitor, &mi)) return m;
  DEVMODEW dm{};
  dm.dmSize = sizeof(dm);
  if (!EnumDisplaySettingsExW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm, 0)) return m;
  m.width = static_cast<int>(dm.dmPelsWidth);
  m.height = static_cast<int>(dm.dmPelsHeight);
  m.refresh = dm.dmDisplayFrequency > 1 ? static_cast<int>(dm.dmDisplayFrequency) : 0;
  if (dm.dmFields & DM_DISPLAYORIENTATION) m.orientation = static_cast<int>(dm.dmDisplayOrientation);
  m.device = mi.szDevice;
  return m;
}

DisplayMode QueryWindowMonitorMode(HWND hwnd) {
  HMONITOR mon = hwnd ? MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY)
                      : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
  return QueryMonitorMode(mon);
}

Size ClampAirPlayResolution(int w, int h, bool keep_portrait) {
  constexpr int kMaxW = 3840, kMaxH = 2160, kMinW = 640, kMinH = 360;
  if (w <= 0 || h <= 0) return {1920, 1080};
  // The limits apply to the landscape form; a kept portrait size is turned back at the end.
  const bool portrait = h > w;
  if (portrait) std::swap(w, h);
  if (w > kMaxW || h > kMaxH) {
    // Integer math (no 3839.999 -> 3838 surprises): scale by the tighter of the two limits.
    if (static_cast<long long>(w) * kMaxH >= static_cast<long long>(h) * kMaxW) {
      h = static_cast<int>(static_cast<long long>(h) * kMaxW / w);
      w = kMaxW;
    } else {
      w = static_cast<int>(static_cast<long long>(w) * kMaxH / h);
      h = kMaxH;
    }
  }
  w = std::max(kMinW, w & ~1);
  h = std::max(kMinH, h & ~1);
  if (portrait && keep_portrait) return {h, w};
  return {w, h};
}

}  // namespace mar
