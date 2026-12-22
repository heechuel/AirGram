#pragma once
#include <algorithm>
#include <cmath>

namespace mar::input {

struct VideoRect {
  double left = 0, top = 0, width = 0, height = 0;
  bool valid() const { return width > 0 && height > 0; }
};

// Where a src_w x src_h video is drawn in a client_w x client_h window: the same letterbox as
// VideoRenderer::LetterboxRect (uniform scale, centered).
inline VideoRect LetterboxRect(int client_w, int client_h, int src_w, int src_h) {
  VideoRect r{0, 0, static_cast<double>(client_w), static_cast<double>(client_h)};
  if (src_w <= 0 || src_h <= 0 || client_w <= 0 || client_h <= 0) return r;
  const double s = std::min(static_cast<double>(client_w) / src_w, static_cast<double>(client_h) / src_h);
  const int w = static_cast<int>(src_w * s + 0.5), h = static_cast<int>(src_h * s + 0.5);
  r.left = (client_w - w) / 2;
  r.top = (client_h - h) / 2;
  r.width = w;
  r.height = h;
  return r;
}

// The part of the picture that shows the Mac's screen. When macOS mirrors a display whose aspect
// differs from the stream (e.g. a 1470x956 pt MacBook screen into 1920x1080), it centers the screen
// with black bars inside the frame. aspect_w/h = the Mac display size reported by the agent; a
// difference under 1% (or an unknown size) leaves the rectangle unchanged.
inline VideoRect FitAspect(const VideoRect& r, int aspect_w, int aspect_h) {
  if (!r.valid() || aspect_w <= 0 || aspect_h <= 0) return r;
  const double want = static_cast<double>(aspect_w) / aspect_h, have = r.width / r.height;
  if (std::abs(want / have - 1.0) < 0.01) return r;
  VideoRect o = r;
  if (want > have) {  // wider screen: bars top and bottom
    o.height = r.width / want;
    o.top = r.top + (r.height - o.height) / 2;
  } else {  // narrower screen: bars left and right
    o.width = r.height * want;
    o.left = r.left + (r.width - o.width) / 2;
  }
  return o;
}

// Client pixel -> normalized video position. Returns false when the point is outside the picture
// (nx/ny are still set, clamped to 0..1, for drags that leave it).
inline bool NormalizeToVideo(const VideoRect& r, double px, double py, double& nx, double& ny) {
  if (!r.valid()) return false;
  const double x = (px - r.left) / r.width, y = (py - r.top) / r.height;
  nx = std::clamp(x, 0.0, 1.0);
  ny = std::clamp(y, 0.0, 1.0);
  return x >= 0 && x <= 1 && y >= 0 && y <= 1;
}

// ---- Receiver-side rotation (MVP 5, docs/mvp5-portrait-design.md) ------------------------------
// rotation = clockwise quarter turns applied to the decoded picture on screen: 0, 90, 180, 270.

// Size of a w x h picture after rotation.
inline void RotatedSize(int rotation, int w, int h, int& out_w, int& out_h) {
  const bool swap = rotation == 90 || rotation == 270;
  out_w = swap ? h : w;
  out_h = swap ? w : h;
}

// Position (u, v) on the rotated picture (0..1) -> position on the decoded frame (0..1). The video
// shader uses the same mapping for its texture coordinates, so touch and picture always agree.
inline void UnrotateNormalized(int rotation, double u, double v, double& sx, double& sy) {
  switch (rotation) {
    case 90: sx = v; sy = 1.0 - u; break;
    case 180: sx = 1.0 - u; sy = 1.0 - v; break;
    case 270: sx = 1.0 - v; sy = u; break;
    default: sx = u; sy = v; break;
  }
}

struct MacPoint {
  double x = 0, y = 0;      // position on the Mac screen, 0..1 (clamped)
  bool inside = false;      // the point is on the Mac screen part of the picture
  double px_w = 0, px_h = 0;  // on-screen pixels spanned by the Mac screen's x and y axes (gestures)
  bool valid = false;       // a picture is laid out (client and frame sizes known)
};

// Client pixel (px, py) -> Mac screen position, for a src_w x src_h frame drawn rotated by
// `rotation` and letterboxed into a client_w x client_h window. aspect_w/h = the Mac display size
// reported by the agent (0 = unknown): the bars macOS puts inside the frame are excluded, in frame
// coordinates, so they are right whatever the rotation.
inline MacPoint MapClientToMac(int client_w, int client_h, int src_w, int src_h, int rotation, int aspect_w,
                               int aspect_h, double px, double py) {
  MacPoint m;
  int dw = 0, dh = 0;
  RotatedSize(rotation, src_w, src_h, dw, dh);
  const VideoRect pic = LetterboxRect(client_w, client_h, dw, dh);
  if (!pic.valid() || src_w <= 0 || src_h <= 0 || client_w <= 0 || client_h <= 0) return m;
  const double u = (px - pic.left) / pic.width, v = (py - pic.top) / pic.height;
  double sx = 0, sy = 0;
  UnrotateNormalized(rotation, u, v, sx, sy);
  const VideoRect frame{0, 0, static_cast<double>(src_w), static_cast<double>(src_h)};
  const VideoRect mac = FitAspect(frame, aspect_w, aspect_h);
  const double x = (sx * src_w - mac.left) / mac.width, y = (sy * src_h - mac.top) / mac.height;
  m.x = std::clamp(x, 0.0, 1.0);
  m.y = std::clamp(y, 0.0, 1.0);
  m.inside = x >= 0 && x <= 1 && y >= 0 && y <= 1;
  const double scale = pic.width / dw;  // uniform letterbox scale
  m.px_w = mac.width * scale;
  m.px_h = mac.height * scale;
  m.valid = true;
  return m;
}

}  // namespace mar::input
