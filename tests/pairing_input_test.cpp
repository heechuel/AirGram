// Pairing code entry in three boxes ([XXXX] - [XXXX] - [XXXX]): filtering, splitting, typing
// with automatic focus moves, Backspace on an empty box, and pasting a whole or partial code.
#include <cstdio>
#include <cstdlib>
#include <string>

#include "input/touch_protocol.h"
#include "ui/pairing_input.h"

using mar::ui::PairingBoxes;

static int failures = 0;

static void Check(bool c, const char* what) {
  if (!c) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
  }
}

static bool Is(const PairingBoxes& b, const char* a, const char* c, const char* d) {
  return b[0] == a && b[1] == c && b[2] == d;
}

int main() {
  using namespace mar::ui;

  // Filtering: letters/digits only, upper-cased.
  Check(FilterPairingSymbols("ab-12 Cd_!\xEA\xB0\x80z") == "AB12CDZ", "filter keeps ASCII letters/digits, upper-cases");
  Check(IsPairingSymbol('a') && IsPairingSymbol('Z') && IsPairingSymbol('7'), "letters and digits accepted");
  Check(!IsPairingSymbol('-') && !IsPairingSymbol(' ') && !IsPairingSymbol(0xAC00), "hyphen, space, Hangul refused");

  // Split / join.
  Check(Is(SplitPairingCode("abcd-efgh-jkmn"), "ABCD", "EFGH", "JKMN"), "split hyphenated lower case");
  Check(Is(SplitPairingCode("ABCDEFGHJKMN"), "ABCD", "EFGH", "JKMN"), "split 12 symbols");
  Check(Is(SplitPairingCode(" ABCD EFGH JKMN \r\n"), "ABCD", "EFGH", "JKMN"), "split with spaces / newline");
  Check(Is(SplitPairingCode("ABCDEF"), "ABCD", "EF", ""), "split short code from the left");
  Check(Is(SplitPairingCode("ABCDEFGHJKMNPQ"), "ABCD", "EFGH", "JKMN"), "split drops symbols past 12");
  Check(Is(SplitPairingCode(""), "", "", ""), "split empty");
  Check(JoinPairingCode(SplitPairingCode("abcdefghjkmn")) == "ABCD-EFGH-JKMN", "join complete");
  Check(JoinPairingCode(SplitPairingCode("ABCDEFGHJKM")).empty(), "join incomplete is empty");
  Check(PairingEmpty(SplitPairingCode("")) && !PairingEmpty(SplitPairingCode("A")), "empty");
  // The joined code derives the same key as the code the Mac shows.
  Check(mar::input::DeriveKey(JoinPairingCode(SplitPairingCode("abcdefghjkmn"))) ==
            mar::input::DeriveKey("ABCD-EFGH-JKMN"),
        "joined code = agent key");

  // Typing: focus moves on when a box is full.
  {
    PairingBoxes b;
    Check(ApplyPairingBoxEdit(b, 0, "abc") == -1, "3 symbols: stay");
    Check(Is(b, "ABC", "", ""), "typed 3");
    Check(ApplyPairingBoxEdit(b, 0, "ABCD") == 1, "4 symbols: next box");
    Check(ApplyPairingBoxEdit(b, 1, "EFGH") == 2, "box 2 full: last box");
    Check(ApplyPairingBoxEdit(b, 2, "JKMN") == -1, "last box full: stay (Pair button / Enter)");
    Check(Is(b, "ABCD", "EFGH", "JKMN") && PairingComplete(b), "complete after typing");
    Check(ApplyPairingBoxEdit(b, 2, "JKMNP") == -1 && b[2] == "JKMN", "last box keeps four");
    Check(ApplyPairingBoxEdit(b, 1, "EF-") == -1 && b[1] == "EF", "hyphen dropped");
  }
  // A fifth symbol typed in a full box goes to the next box.
  {
    PairingBoxes b = SplitPairingCode("ABCD");
    Check(ApplyPairingBoxEdit(b, 0, "ABCDE") == 1, "overflow: focus on next box");
    Check(Is(b, "ABCD", "E", ""), "overflow symbol in next box");
  }

  // Paste: a whole code into any box fills all three.
  for (int box = 0; box < 3; ++box) {
    PairingBoxes b = SplitPairingCode("ZZZZYY");
    Check(ApplyPairingBoxEdit(b, box, b[box] + "WXYZ23456789", "wxyz-2345-6789") == 2, "paste whole code: last box");
    Check(Is(b, "WXYZ", "2345", "6789"), "paste whole code (hyphenated) refills all boxes");
  }
  {
    PairingBoxes b;
    Check(ApplyPairingBoxEdit(b, 0, "WXYZ23456789") == 2 && Is(b, "WXYZ", "2345", "6789"), "paste 12 symbols");
    PairingBoxes c;
    Check(ApplyPairingBoxEdit(c, 0, "wxyz 2345 6789\r\n") == 2 && Is(c, "WXYZ", "2345", "6789"),
          "paste with spaces and newline");
  }
  // Paste of a partial code continues into the following boxes.
  {
    PairingBoxes b;
    Check(ApplyPairingBoxEdit(b, 0, "ABCD-EF") == 1 && Is(b, "ABCD", "EF", ""), "partial paste 6");
    PairingBoxes c;
    Check(ApplyPairingBoxEdit(c, 1, "EFGH-JKMN") == 2 && Is(c, "", "EFGH", "JKMN"), "paste 8 into box 2");
    PairingBoxes d;
    Check(ApplyPairingBoxEdit(d, 0, "ABCDEFGH") == 2 && Is(d, "ABCD", "EFGH", ""), "paste 8 into box 1: last box next");
  }

  // Backspace on an empty box: previous box, its last symbol removed.
  {
    PairingBoxes b = SplitPairingCode("ABCDEFGH");
    Check(ApplyPairingBackspace(b, 2) == 1 && Is(b, "ABCD", "EFG", ""), "backspace from empty last box");
    Check(ApplyPairingBackspace(b, 1) == -1, "non-empty box: normal backspace");
    PairingBoxes e;
    Check(ApplyPairingBackspace(e, 0) == -1, "first box: nothing before");
    Check(ApplyPairingBackspace(e, 1) == 0 && Is(e, "", "", ""), "all empty: moves back");
  }

  if (failures == 0) std::printf("pairing_input_test: OK\n");
  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
