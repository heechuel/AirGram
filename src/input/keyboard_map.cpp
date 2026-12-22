#include "input/keyboard_map.h"

namespace mar::input {
namespace {

constexpr std::uint32_t kVkHangul = 0x15;  // VK_HANGUL / VK_KANA
constexpr std::uint32_t kVkHanja = 0x19;   // VK_HANJA / VK_KANJI
constexpr std::uint16_t kScanHangul = 0xF2;  // dedicated 한/영 key of Korean keyboards
constexpr std::uint16_t kScanHanja = 0xF1;
constexpr std::uint16_t kScanAlt = 0x38;

// Set 1 scan codes 0x00..0x7F without the extended flag. -1 = not forwarded.
constexpr int kPlain[128] = {
    // 0x00      Esc   1     2     3     4     5     6     7     8     9     0     -     =     Bksp  Tab
    -1,        0x35, 0x12, 0x13, 0x14, 0x15, 0x17, 0x16, 0x1A, 0x1C, 0x19, 0x1D, 0x1B, 0x18, 0x33, 0x30,
    // 0x10 Q  W     E     R     T     Y     U     I     O     P     [     ]     Enter LCtrl A     S
    0x0C,      0x0D, 0x0E, 0x0F, 0x11, 0x10, 0x20, 0x22, 0x1F, 0x23, 0x21, 0x1E, 0x24, -1,   0x00, 0x01,
    // 0x20 D  F     G     H     J     K     L     ;     '     `     LShft \     Z     X     C     V
    0x02,      0x03, 0x05, 0x04, 0x26, 0x28, 0x25, 0x29, 0x27, 0x32, -1,   0x2A, 0x06, 0x07, 0x08, 0x09,
    // 0x30 B  N     M     ,     .     /     RShft KP*   LAlt  Space Caps  F1    F2    F3    F4    F5
    0x0B,      0x2D, 0x2E, 0x2B, 0x2F, 0x2C, -1,   0x43, -1,   0x31, 0x39, 0x7A, 0x78, 0x63, 0x76, 0x60,
    // 0x40 F6 F7    F8    F9    F10   Pause Scrl  KP7   KP8   KP9   KP-   KP4   KP5   KP6   KP+   KP1
    0x61,      0x62, 0x64, 0x65, 0x6D, -1,   -1,   0x59, 0x5B, 0x5C, 0x4E, 0x56, 0x57, 0x58, 0x45, 0x53,
    // 0x50 KP2 KP3  KP0   KP.   -     -     ISO\  F11   F12   KP=   -     -     -     -     -     -
    0x54,      0x55, 0x52, 0x41, -1,   -1,   0x0A, 0x67, 0x6F, 0x51, -1,   -1,   -1,   -1,   -1,   -1,
    // 0x60 -  -     -     -     F13   F14   F15   F16   F17   F18   F19   -     -     -     -     -
    -1,        -1,   -1,   -1,   0x69, 0x6B, 0x71, 0x6A, 0x40, 0x4F, 0x50, -1,   -1,   -1,   -1,   -1,
    // 0x70 -  -     -     JIS_  -     -     -     -     -     -     -     -     -     JIS¥  -     -
    -1,        -1,   -1,   0x5E, -1,   -1,   -1,   -1,   -1,   -1,   -1,   -1,   -1,   0x5D, -1,   -1,
};

int MapExtended(std::uint16_t scan) {
  switch (scan) {
    case 0x1C: return 0x4C;  // keypad Enter
    case 0x35: return 0x4B;  // keypad /
    case 0x45: return 0x47;  // NumLock -> keypad Clear
    case 0x47: return 0x73;  // Home
    case 0x48: return 0x7E;  // Up
    case 0x49: return 0x74;  // Page Up
    case 0x4B: return 0x7B;  // Left
    case 0x4D: return 0x7C;  // Right
    case 0x4F: return 0x77;  // End
    case 0x50: return 0x7D;  // Down
    case 0x51: return 0x79;  // Page Down
    case 0x52: return 0x72;  // Insert -> Help
    case 0x53: return 0x75;  // Delete -> Forward Delete
    default: return -1;      // Windows keys, Apps, PrintScreen, media keys, ...
  }
}

}  // namespace

const char* ToString(HangulMode m) {
  switch (m) {
    case HangulMode::CapsLock: return "caps_lock";
    case HangulMode::MacSwitch: return "mac_switch";
    case HangulMode::CmdSpace: return "cmd_space";
    case HangulMode::OptionSpace: return "option_space";
    case HangulMode::ShiftSpace: return "shift_space";
    case HangulMode::RightCommand: return "right_command";
    default: return "ctrl_space";
  }
}

HangulMode HangulModeFromString(std::string_view s) {
  for (auto m : {HangulMode::CapsLock, HangulMode::MacSwitch, HangulMode::CmdSpace, HangulMode::OptionSpace,
                 HangulMode::ShiftSpace, HangulMode::RightCommand})
    if (s == ToString(m)) return m;
  return HangulMode::CtrlSpace;
}

int MapScanCode(std::uint16_t scan, bool extended, bool swap_ctrl_cmd) {
  switch (scan) {  // modifiers
    case 0x1D:
      return extended ? (swap_ctrl_cmd ? kvk::kRightCommand : kvk::kRightControl)
                      : (swap_ctrl_cmd ? kvk::kCommand : kvk::kControl);
    case kScanAlt: return extended ? kvk::kRightOption : kvk::kOption;
    case 0x2A: return extended ? -1 : kvk::kShift;  // E0 2A: fake shift around PrintScreen
    case 0x36: return extended ? -1 : kvk::kRightShift;
    default: break;
  }
  if (scan >= 128) return -1;
  return extended ? MapExtended(scan) : kPlain[scan];
}

bool IsModifierKey(std::uint8_t k) {
  return k == kvk::kCommand || k == kvk::kRightCommand || k == kvk::kShift || k == kvk::kRightShift ||
         k == kvk::kOption || k == kvk::kRightOption || k == kvk::kControl || k == kvk::kRightControl ||
         k == kvk::kFunction;
}

bool KeyboardState::IsHangulKey(const KeyInput& in, const KeyMapOptions& opt) {
  if (in.scan == kScanAlt && in.extended) return opt.right_alt_hangul;  // right Alt (VK_HANGUL on Korean layouts)
  return in.vk == kVkHangul || (in.scan == kScanHangul && !in.extended);
}

bool KeyboardState::any_held() const {
  for (auto b : held_)
    if (b) return true;
  return false;
}

void KeyboardState::Set(std::uint8_t k, bool on) {
  const auto bit = static_cast<std::uint8_t>(1u << (k & 7));
  if (on) held_[k >> 3] |= bit;
  else held_[k >> 3] &= static_cast<std::uint8_t>(~bit);
}

KeyMessage KeyboardState::Event(std::uint8_t k, bool down, bool repeat) {
  Set(k, down);
  KeyMessage m;
  m.key = k;
  m.flags = static_cast<std::uint8_t>(kKeyEvent | (down ? kKeyDown : 0) | (repeat ? kKeyRepeat : 0));
  m.held = held_;
  return m;
}

std::vector<KeyMessage> KeyboardState::OnKey(const KeyInput& in, const KeyMapOptions& opt) {
  std::vector<KeyMessage> out;
  const auto physical = static_cast<std::uint16_t>(in.scan | (in.extended ? 0x100 : 0));

  // 한/영: once per press (repeats and the release do nothing; some keyboards send no release).
  if (IsHangulKey(in, opt)) {
    hangul_seen_ = true;
    if (!in.down || in.repeat) return out;
    if (in.time_ms != 0 && hangul_fired_ && in.time_ms - last_hangul_ms_ < kHangulDebounceMs) return out;
    hangul_fired_ = in.time_ms != 0;
    last_hangul_ms_ = in.time_ms;
    // Modifier+Space: a modifier the user already holds stays held (only Space is sent).
    auto combo = [&](std::uint8_t mod) {
      const bool mod_held = held(mod);
      if (!mod_held) out.push_back(Event(mod, true, false));
      out.push_back(Event(kvk::kSpace, true, false));
      out.push_back(Event(kvk::kSpace, false, false));
      if (!mod_held) out.push_back(Event(mod, false, false));
    };
    auto tap = [&](std::uint8_t k) {
      if (held(k)) return;
      out.push_back(Event(k, true, false));
      out.push_back(Event(k, false, false));
    };
    switch (opt.hangul) {
      case HangulMode::CtrlSpace: combo(kvk::kControl); break;
      case HangulMode::CmdSpace: combo(kvk::kCommand); break;
      case HangulMode::OptionSpace: combo(kvk::kOption); break;
      case HangulMode::ShiftSpace: combo(kvk::kShift); break;
      case HangulMode::CapsLock: tap(kvk::kCapsLock); break;
      case HangulMode::RightCommand: tap(kvk::kRightCommand); break;
      case HangulMode::MacSwitch: {
        KeyMessage m;
        m.flags = kKeyInputSource;
        m.held = held_;
        out.push_back(m);
        break;
      }
    }
    return out;
  }
  if (in.vk == kVkHanja || (in.scan == kScanHanja && !in.extended)) return out;  // 한자: not forwarded

  if (!in.down) {
    const auto it = pressed_.find(physical);
    if (it == pressed_.end()) return out;  // never sent down (pressed before forwarding started)
    const std::uint8_t k = it->second;
    pressed_.erase(it);
    // Another physical key may still hold the same kVK (e.g. both keypad and main Enter): keep it.
    for (const auto& p : pressed_)
      if (p.second == k) return out;
    out.push_back(Event(k, false, false));
    return out;
  }

  const auto it = pressed_.find(physical);
  if (it != pressed_.end()) {  // auto-repeat (or a duplicate down): same kVK as the press
    out.push_back(Event(it->second, true, true));
    return out;
  }
  const int mapped = MapScanCode(in.scan, in.extended, opt.swap_ctrl_cmd);
  if (mapped < 0) return out;
  const auto k = static_cast<std::uint8_t>(mapped);
  pressed_[physical] = k;
  out.push_back(Event(k, true, false));
  return out;
}

std::vector<KeyMessage> KeyboardState::ReleaseAll() {
  std::vector<KeyMessage> out;
  pressed_.clear();
  if (!any_held()) return out;
  held_ = {};
  KeyMessage m;
  m.flags = kKeyReleaseAll;
  out.push_back(m);
  return out;
}

}  // namespace mar::input
