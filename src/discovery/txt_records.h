#pragma once
#include <string>
#include <utility>
#include <vector>

#include "common/config.h"

namespace mar::discovery {

using TxtRecord = std::vector<std::pair<std::string, std::string>>;

// Public TXT values used by open-source receivers (UxPlay lib/dnssdint.h and lib/global.h,
// tag v1.73.7). Kept here as plain constants so discovery does not depend on the protocol lib.
namespace txt {
inline constexpr const char* kModel = "AppleTV3,2";
inline constexpr const char* kSourceVersion = "220.68";
inline constexpr const char* kFeatures = "0x5A7FFEE6,0x0";  // default; runtime value is Config::features
inline constexpr const char* kAirplayFlags = "0x4";
inline constexpr const char* kVv = "2";
}  // namespace txt

// "AA:BB:CC:DD:EE:FF" -> "AABBCCDDEEFF"
std::string CompactDeviceId(const std::string& device_id);

// _raop._tcp instance name: "AABBCCDDEEFF@<device name>"
std::string RaopInstanceName(const Config& cfg);

TxtRecord BuildAirplayTxt(const Config& cfg);
TxtRecord BuildRaopTxt(const Config& cfg);

// Wire format used in mDNS TXT RDATA and in the /info reply: length-prefixed "key=value".
std::string EncodeTxt(const TxtRecord& rec);

// Total wire size of a TXT record (each entry: 1 length byte + "key=value").
size_t TxtWireSize(const TxtRecord& rec);

}  // namespace mar::discovery
