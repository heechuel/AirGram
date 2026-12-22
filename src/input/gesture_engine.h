#pragma once
#include <cstdint>
#include <functional>
#include <map>

namespace mar::input {

constexpr std::uint8_t kLeftBit = 1;
constexpr std::uint8_t kRightBit = 2;

struct PointerEvent {
  enum class Kind { Touch, Pen };
  enum class Phase { Down, Update, Up, Cancel };
  std::uint32_t id = 0;
  Kind kind = Kind::Touch;
  Phase phase = Phase::Update;
  double x = 0, y = 0;     // normalized video position (0..1)
  bool in_contact = false;  // pen: false while hovering
  bool barrel = false;      // pen side button
  std::int64_t t_ms = 0;
};

// What the Mac should do: cursor position, held buttons, click count of the current press and a
// one-shot scroll amount (normalized to the video size). Every emitted state becomes one packet.
struct PointerState {
  float x = 0, y = 0;
  bool pointer_valid = false;  // false: do not move the cursor (scroll-only updates)
  std::uint8_t buttons = 0;    // bit0 left, bit1 right
  std::uint8_t click_count = 0;
  float scroll_dx = 0, scroll_dy = 0;
};

// Platform-independent gesture recognizer (docs/mvp4-touch-design.md 2.3).
//   finger tap = left click (re-tap within 300 ms / 20 px = double / triple click)
//   finger moved > 8 px while down = left drag from the touch-down point
//   finger held 500 ms without moving = right click
//   two fingers = scroll (content follows the fingers)
//   pen hover = move, pen tip = left button (right with the side button), same double-tap rule
class GestureEngine {
 public:
  static constexpr double kSlopPx = 8.0;
  static constexpr std::int64_t kLongPressMs = 500;
  static constexpr std::int64_t kDoubleTapMs = 300;
  static constexpr double kDoubleTapPx = 20.0;
  static constexpr std::int64_t kKeepAliveMs = 100;

  using Emit = std::function<void(const PointerState&)>;
  explicit GestureEngine(Emit emit) : emit_(std::move(emit)) {}

  // Size of the video picture on screen in pixels (for the pixel thresholds).
  void SetPixelSize(double w, double h) {
    px_w_ = w > 0 ? w : 1;
    px_h_ = h > 0 ? h : 1;
  }
  void OnPointer(const PointerEvent& e);
  // Long-press timer and keep-alive (re-sends the held state every 100 ms). Call every ~20-50 ms.
  void Tick(std::int64_t now_ms);
  // Releases everything (window lost capture, feature switched off, session ended).
  void Reset();
  bool busy() const { return mode_ != Mode::Idle || pen_down_; }

 private:
  enum class Mode { Idle, Pending, Dragging, LongPressed, Scrolling };
  struct Pt {
    double x = 0, y = 0;
  };

  double DistPx(Pt a, Pt b) const;
  void Send(PointerState s, std::int64_t t);
  std::uint8_t ClickCount(Pt at, std::int64_t t);
  Pt Centroid() const;
  void OnTouch(const PointerEvent& e);
  void OnPen(const PointerEvent& e);

  Emit emit_;
  double px_w_ = 1, px_h_ = 1;
  Mode mode_ = Mode::Idle;
  std::map<std::uint32_t, Pt> fingers_;
  std::uint32_t primary_ = 0;
  Pt start_{}, cur_{};
  std::int64_t start_t_ = 0;
  Pt scroll_prev_{};
  // Double-tap bookkeeping (shared by finger taps and pen presses).
  std::int64_t last_click_t_ = -1'000'000;
  Pt last_click_pos_{};
  std::uint8_t last_click_count_ = 0;
  // Pen.
  bool pen_down_ = false;
  std::uint8_t pen_button_ = 0;
  std::uint8_t pen_clicks_ = 0;
  // Last emitted state (keep-alive).
  PointerState last_{};
  std::int64_t last_emit_t_ = 0;
};

}  // namespace mar::input
