#include "input/gesture_engine.h"

#include <cmath>

namespace mar::input {

double GestureEngine::DistPx(Pt a, Pt b) const {
  return std::hypot((a.x - b.x) * px_w_, (a.y - b.y) * px_h_);
}

void GestureEngine::Send(PointerState s, std::int64_t t) {
  emit_(s);
  s.scroll_dx = s.scroll_dy = 0;  // a keep-alive must never repeat a scroll
  last_ = s;
  last_emit_t_ = t;
}

// Click count for a press at `at`: continues a double/triple click when the previous click was
// recent and close, otherwise starts at 1.
std::uint8_t GestureEngine::ClickCount(Pt at, std::int64_t t) {
  std::uint8_t n = 1;
  if (t - last_click_t_ <= kDoubleTapMs && DistPx(at, last_click_pos_) <= kDoubleTapPx && last_click_count_ < 3)
    n = static_cast<std::uint8_t>(last_click_count_ + 1);
  return n;
}

GestureEngine::Pt GestureEngine::Centroid() const {
  Pt c;
  if (fingers_.empty()) return c;
  for (const auto& [id, p] : fingers_) {
    c.x += p.x;
    c.y += p.y;
  }
  c.x /= static_cast<double>(fingers_.size());
  c.y /= static_cast<double>(fingers_.size());
  return c;
}

void GestureEngine::OnPointer(const PointerEvent& e) {
  if (e.phase == PointerEvent::Phase::Cancel) {
    Reset();
    return;
  }
  if (e.kind == PointerEvent::Kind::Pen) OnPen(e);
  else OnTouch(e);
}

void GestureEngine::OnTouch(const PointerEvent& e) {
  if (pen_down_) return;  // palm / finger while the pen is writing: ignore
  const Pt p{e.x, e.y};
  using Ph = PointerEvent::Phase;
  if (e.phase == Ph::Down) fingers_[e.id] = p;
  else if (e.phase == Ph::Update) {
    auto it = fingers_.find(e.id);
    if (it == fingers_.end()) return;  // contact started outside the picture
    it->second = p;
  }

  switch (mode_) {
    case Mode::Idle:
      if (e.phase == Ph::Down) {
        primary_ = e.id;
        start_ = cur_ = p;
        start_t_ = e.t_ms;
        mode_ = Mode::Pending;
        Send({static_cast<float>(p.x), static_cast<float>(p.y), true, 0, 0}, e.t_ms);  // cursor follows the finger
      }
      break;

    case Mode::Pending:
      if (e.phase == Ph::Down && e.id != primary_) {  // second finger: scroll
        mode_ = Mode::Scrolling;
        scroll_prev_ = Centroid();
        break;
      }
      if (e.id != primary_) break;
      if (e.phase == Ph::Update) {
        cur_ = p;
        if (DistPx(start_, cur_) > kSlopPx) {
          mode_ = Mode::Dragging;
          Send({static_cast<float>(start_.x), static_cast<float>(start_.y), true, kLeftBit, 1}, e.t_ms);
          Send({static_cast<float>(cur_.x), static_cast<float>(cur_.y), true, kLeftBit, 1}, e.t_ms);
        }
      } else if (e.phase == Ph::Up) {
        const std::uint8_t n = ClickCount(start_, e.t_ms);
        Send({static_cast<float>(start_.x), static_cast<float>(start_.y), true, kLeftBit, n}, e.t_ms);
        Send({static_cast<float>(start_.x), static_cast<float>(start_.y), true, 0, n}, e.t_ms);
        last_click_t_ = e.t_ms;
        last_click_pos_ = start_;
        last_click_count_ = n;
        mode_ = Mode::Idle;
      }
      break;

    case Mode::Dragging:
      if (e.id != primary_) break;  // extra fingers do not change a drag
      if (e.phase == Ph::Update) {
        cur_ = p;
        Send({static_cast<float>(p.x), static_cast<float>(p.y), true, kLeftBit, 1}, e.t_ms);
      } else if (e.phase == Ph::Up) {
        Send({static_cast<float>(p.x), static_cast<float>(p.y), true, 0, 1}, e.t_ms);
        mode_ = Mode::LongPressed;  // reuse "wait for all fingers up"
      }
      break;

    case Mode::LongPressed:
      break;

    case Mode::Scrolling:
      if (e.phase == Ph::Update) {
        const Pt c = Centroid();
        PointerState s;
        s.scroll_dx = static_cast<float>(c.x - scroll_prev_.x);
        s.scroll_dy = static_cast<float>(c.y - scroll_prev_.y);
        scroll_prev_ = c;
        if (s.scroll_dx != 0 || s.scroll_dy != 0) Send(s, e.t_ms);
      }
      break;
  }

  if (e.phase == Ph::Up) {
    fingers_.erase(e.id);
    if (mode_ == Mode::Scrolling) scroll_prev_ = Centroid();  // no jump when a finger lifts
    if (fingers_.empty() && mode_ != Mode::Pending) mode_ = Mode::Idle;
  }
}

void GestureEngine::OnPen(const PointerEvent& e) {
  using Ph = PointerEvent::Phase;
  const float x = static_cast<float>(e.x), y = static_cast<float>(e.y);
  if (!pen_down_) {
    if (e.phase == Ph::Down || (e.phase == Ph::Update && e.in_contact)) {
      pen_down_ = true;
      pen_button_ = e.barrel ? kRightBit : kLeftBit;
      pen_clicks_ = ClickCount({e.x, e.y}, e.t_ms);
      last_click_t_ = e.t_ms;
      last_click_pos_ = {e.x, e.y};
      last_click_count_ = pen_clicks_;
      Send({x, y, true, pen_button_, pen_clicks_}, e.t_ms);
    } else if (e.phase == Ph::Update) {
      Send({x, y, true, 0, 0}, e.t_ms);  // hover: move the cursor
    }
    return;
  }
  if (e.phase == Ph::Up || (e.phase == Ph::Update && !e.in_contact)) {
    pen_down_ = false;
    Send({x, y, true, 0, pen_clicks_}, e.t_ms);
    last_click_t_ = e.t_ms;  // the double-tap window counts from the release
  } else {
    Send({x, y, true, pen_button_, pen_clicks_}, e.t_ms);
  }
}

void GestureEngine::Tick(std::int64_t now_ms) {
  if (mode_ == Mode::Pending && now_ms - start_t_ >= kLongPressMs) {
    const float x = static_cast<float>(start_.x), y = static_cast<float>(start_.y);
    Send({x, y, true, kRightBit, 1}, now_ms);
    Send({x, y, true, 0, 1}, now_ms);
    mode_ = Mode::LongPressed;
    return;
  }
  if (last_.buttons != 0 && now_ms - last_emit_t_ >= kKeepAliveMs) Send(last_, now_ms);
}

void GestureEngine::Reset() {
  const bool held = last_.buttons != 0;
  fingers_.clear();
  mode_ = Mode::Idle;
  pen_down_ = false;
  if (held) {
    PointerState s = last_;
    s.buttons = 0;
    Send(s, last_emit_t_);
  }
}

}  // namespace mar::input
