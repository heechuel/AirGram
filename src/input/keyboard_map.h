#pragma once
#include <cstdint>
#include <map>
#include <string_view>
#include <vector>

#include "input/touch_protocol.h"

// MVP 6 keyboard forwarding (docs/mvp6-keyboard-design.md 2.6): physical scan codes of the
// receiver's keyboard -> macOS virtual key codes (kVK_*), the Ctrl <-> Command swap, the 한/영 key
// and the set of keys held on the Mac. Pure logic, no Win32 calls: unit tested in keyboard_test.
namespace mar::input {

// macOS virtual key codes (HIToolbox/Events.h) used outside the plain table.
namespace kvk {
constexpr std::uint8_t kSpace = 0x31, kCommand = 0x37, kShift = 0x38, kCapsLock = 0x39, kOption = 0x3A,
                       kControl = 0x3B, kRightCommand = 0x36, kRightShift = 0x3C, kRightOption = 0x3D,
                       kRightControl = 0x3E, kFunction = 0x3F;
}  // namespace kvk

// How the 한/영 key switches the Mac input source. The key combinations are sent as real Mac keys
// (not affected by the Ctrl <-> Command swap): pick the one the Mac itself uses to switch.
enum class HangulMode : std::uint8_t {
  CtrlSpace = 0,     // Control+Space (macOS "이전 입력 소스 선택"); KeyMapOptions default (the config default is MacSwitch)
  CapsLock = 1,      // CapsLock (experimental: macOS may ignore a synthetic CapsLock for this)
  MacSwitch = 2,     // the config default (1.4.1): no key, the agent switches between Korean and the Latin layout itself (TIS)
  CmdSpace = 3,      // Command+Space
  OptionSpace = 4,   // Option+Space
  ShiftSpace = 5,    // Shift+Space
  RightCommand = 6,  // a tap of the right Command key (Mac utilities that switch on it)
};
// "ctrl_space", "caps_lock", "mac_switch", "cmd_space", "option_space", "shift_space", "right_command"
const char* ToString(HangulMode m);
HangulMode HangulModeFromString(std::string_view s);  // unknown -> CtrlSpace

struct KeyMapOptions {
  bool swap_ctrl_cmd = true;     // Ctrl -> Command (else Control); Alt is always Option
  HangulMode hangul = HangulMode::CtrlSpace;
  bool right_alt_hangul = true;  // the right Alt key is a 한/영 key (else right Option)
};

// PC/AT set 1 scan code (lParam bits 16..23) and its extended flag (bit 24) -> kVK, or -1 for keys
// that are not forwarded (Windows keys, Apps, PrintScreen, Pause, ScrollLock, media keys, 한/영,
// 한자). The right Alt maps to right Option here; the 한/영 decision is KeyboardState's.
int MapScanCode(std::uint16_t scan, bool extended, bool swap_ctrl_cmd);
bool IsModifierKey(std::uint8_t kvk);

// One keyboard message as the window saw it.
struct KeyInput {
  std::uint32_t vk = 0;      // wParam (VK_HANGUL / VK_HANJA are recognized by it)
  std::uint16_t scan = 0;    // lParam bits 16..23 (0: derive from vk before calling)
  bool extended = false;     // lParam bit 24
  bool down = false;         // WM_KEYDOWN / WM_SYSKEYDOWN
  bool repeat = false;       // lParam bit 30 on a down: the key was already down
  std::uint32_t time_ms = 0; // GetMessageTime (0: unknown, no 한/영 debounce)
};

// One Key packet to send.
struct KeyMessage {
  std::uint8_t key = 0;    // kVK of the event (kKeyEvent)
  std::uint8_t flags = 0;  // KeyFlags
  KeyBitmap held{};        // keys held on the Mac after this message
  bool operator==(const KeyMessage&) const = default;
};

// Keys held on the Mac, from the receiver's point of view. Window thread only.
class KeyboardState {
 public:
  // The packets for one key message, in order (none for unmapped keys or a release of a key that
  // was never sent down). A physical key is released as the kVK it was pressed as, so changing the
  // swap while it is held cannot leave the old key down.
  std::vector<KeyMessage> OnKey(const KeyInput& in, const KeyMapOptions& opt);
  // Nothing held: empty. Otherwise one message with kKeyReleaseAll and an empty bitmap.
  std::vector<KeyMessage> ReleaseAll();
  // Same bitmap again, no event (sent every 100 ms while keys are held).
  KeyMessage Keepalive() const { return KeyMessage{0, 0, held_}; }

  bool any_held() const;
  bool held(std::uint8_t kvk) const { return (held_[kvk >> 3] >> (kvk & 7)) & 1; }
  const KeyBitmap& bitmap() const { return held_; }
  // 한/영 key seen (for a one-time log of how this keyboard reports it).
  bool hangul_seen() const { return hangul_seen_; }

  static bool IsHangulKey(const KeyInput& in, const KeyMapOptions& opt);
  // A 한/영 press closer than this to the previous one is the same press reported twice (one
  // physical key seen as both VK_HANGUL and right Alt): acting on both would switch back again.
  static constexpr std::uint32_t kHangulDebounceMs = 150;

 private:
  KeyMessage Event(std::uint8_t kvk, bool down, bool repeat);
  void Set(std::uint8_t kvk, bool on);

  KeyBitmap held_{};
  std::map<std::uint16_t, std::uint8_t> pressed_;  // physical key (scan | extended << 8) -> kVK sent
  bool hangul_seen_ = false;
  std::uint32_t last_hangul_ms_ = 0;  // time of the last 한/영 press acted on (debounce)
  bool hangul_fired_ = false;
};

}  // namespace mar::input
