#pragma once
#include <windows.h>

#include <string>

namespace mar {

struct DisplayMode {
  int width = 0;    // physical pixels (not affected by Windows DPI scaling)
  int height = 0;
  int refresh = 0;  // Hz, 0 if unknown
  int orientation = 0;  // dmDisplayOrientation: 0 = DMDO_DEFAULT, 1 = 90, 2 = 180, 3 = 270 (logged only)
  std::wstring device;  // e.g. \\.\DISPLAY1
  bool ok() const { return width > 0 && height > 0; }
  // Portrait from the pixel size: dmPelsWidth/Height already follow the rotation.
  bool portrait() const { return height > width; }
};

// Current display mode of a monitor, from EnumDisplaySettingsExW(ENUM_CURRENT_SETTINGS). Display
// modes are always in physical pixels, so 125%/150% scaling does not change the result.
DisplayMode QueryMonitorMode(HMONITOR monitor);
// Monitor that shows the window (primary monitor if hwnd is null).
DisplayMode QueryWindowMonitorMode(HWND hwnd);

// Size to advertise to AirPlay senders for a monitor of w x h: even width/height, aspect ratio kept
// when scaling down. Landscape: at most 3840x2160, at least 640x360. A portrait monitor (h > w)
// stays portrait with keep_portrait (MVP 5: at most 2160x3840, at least 360x640); without it the
// size is turned landscape as before.
struct Size {
  int width = 0;
  int height = 0;
};
Size ClampAirPlayResolution(int w, int h, bool keep_portrait = false);

}  // namespace mar
