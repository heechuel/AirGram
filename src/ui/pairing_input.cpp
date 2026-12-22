#include "ui/pairing_input.h"

#include <algorithm>

namespace mar::ui {

bool IsPairingSymbol(unsigned int c) {
  return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

std::string FilterPairingSymbols(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (char ch : text) {
    const auto c = static_cast<unsigned char>(ch);
    if (!IsPairingSymbol(c)) continue;
    out.push_back(c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : static_cast<char>(c));
  }
  return out;
}

PairingBoxes SplitPairingCode(std::string_view code) {
  const std::string s = FilterPairingSymbols(code);
  PairingBoxes b;
  for (int i = 0; i < kPairingBoxes; ++i) {
    const std::size_t at = static_cast<std::size_t>(i * kPairingBoxLen);
    if (at < s.size()) b[i] = s.substr(at, kPairingBoxLen);
  }
  return b;
}

bool PairingComplete(const PairingBoxes& boxes) {
  return std::all_of(boxes.begin(), boxes.end(),
                     [](const std::string& b) { return b.size() == static_cast<std::size_t>(kPairingBoxLen); });
}

bool PairingEmpty(const PairingBoxes& boxes) {
  return std::all_of(boxes.begin(), boxes.end(), [](const std::string& b) { return b.empty(); });
}

std::string JoinPairingCode(const PairingBoxes& boxes) {
  if (!PairingComplete(boxes)) return {};
  return boxes[0] + "-" + boxes[1] + "-" + boxes[2];
}

int ApplyPairingBoxEdit(PairingBoxes& boxes, int box, std::string_view text, std::string_view paste) {
  if (box < 0 || box >= kPairingBoxes) return -1;
  const std::string pasted = FilterPairingSymbols(paste);
  const std::string s = pasted.size() >= static_cast<std::size_t>(kPairingCodeLen) ? pasted : FilterPairingSymbols(text);
  if (s.size() >= static_cast<std::size_t>(kPairingCodeLen)) {  // a whole code, wherever it was pasted
    boxes = SplitPairingCode(s);
    return kPairingBoxes - 1;
  }
  const std::size_t len = static_cast<std::size_t>(kPairingBoxLen);
  boxes[box] = s.substr(0, len);
  if (s.size() <= len) return s.size() == len && box + 1 < kPairingBoxes ? box + 1 : -1;
  // Overflow into the following boxes, four symbols each, over what they held at the start.
  std::size_t at = len;
  int last = box;
  for (int i = box + 1; i < kPairingBoxes && at < s.size(); ++i) {
    const std::string part = s.substr(at, len);
    at += part.size();
    boxes[i] = part + (boxes[i].size() > part.size() ? boxes[i].substr(part.size()) : std::string());
    last = i;
  }
  if (last == box) return -1;  // last box overfilled: the extra symbols are dropped
  // The box where the last symbol landed; on to the next one when it is full.
  if (boxes[last].size() == len && last + 1 < kPairingBoxes) return last + 1;
  return last;
}

int ApplyPairingBackspace(PairingBoxes& boxes, int box) {
  if (box <= 0 || box >= kPairingBoxes || !boxes[box].empty()) return -1;
  if (!boxes[box - 1].empty()) boxes[box - 1].pop_back();
  return box - 1;
}

}  // namespace mar::ui
