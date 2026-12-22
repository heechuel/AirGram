#pragma once
// Pairing code entry for the F1 "터치 / 펜" tab: three boxes of four symbols, [XXXX] - [XXXX] - [XXXX].
// Pure string logic, no ImGui, so the typing / paste / focus rules are unit tested
// (tests/pairing_input_test.cpp); overlay.cpp only wires it to the three InputText widgets.
#include <array>
#include <string>
#include <string_view>

namespace mar::ui {

inline constexpr int kPairingBoxes = 3;
inline constexpr int kPairingBoxLen = 4;
inline constexpr int kPairingCodeLen = kPairingBoxes * kPairingBoxLen;  // 12

using PairingBoxes = std::array<std::string, kPairingBoxes>;

// Upper-cased ASCII letters and digits of `text`; everything else (hyphens, spaces, other
// characters) is dropped.
std::string FilterPairingSymbols(std::string_view text);

// True for a character a box accepts (ASCII letter or digit). Lower case is accepted: the box
// upper-cases it.
bool IsPairingSymbol(unsigned int c);

// "abcd-efgh-jkmn", "ABCDEFGHJKMN", " ABCD EFGH JKMN " -> {"ABCD", "EFGH", "JKMN"}. A shorter code
// fills the boxes from the left; symbols past 12 are dropped.
PairingBoxes SplitPairingCode(std::string_view code);

// "XXXX-XXXX-XXXX" when all three boxes are full, otherwise "".
std::string JoinPairingCode(const PairingBoxes& boxes);

bool PairingComplete(const PairingBoxes& boxes);
bool PairingEmpty(const PairingBoxes& boxes);

// Box `box` now holds `text` (after typing or Ctrl+V; the widget may hold more than four symbols).
// - 12 or more symbols (a whole code pasted into any box): all three boxes are refilled from the
//   start, and the focus goes to the last box.
// - More than four: the box keeps four, the rest goes into the following boxes (replacing their
//   start), and the focus goes to the box where the last symbol landed.
// - Exactly four (box filled by typing): the focus moves on to the next box.
// Returns the box to focus next, or -1 to keep the focus where it is.
// `paste`: the clipboard text when the edit was a Ctrl+V; a whole code there replaces what the box held.
int ApplyPairingBoxEdit(PairingBoxes& boxes, int box, std::string_view text, std::string_view paste = {});

// Backspace pressed in box `box` while it was already empty: the box to move to (its last symbol is
// removed, as if the Backspace had continued there), or -1 when there is nothing before it.
int ApplyPairingBackspace(PairingBoxes& boxes, int box);

}  // namespace mar::ui
