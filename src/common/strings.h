#pragma once
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace mar {

std::wstring Utf8ToWide(std::string_view s);
std::string WideToUtf8(std::wstring_view s);
std::string ToHex(std::span<const std::uint8_t> bytes, bool upper = false);

}  // namespace mar
