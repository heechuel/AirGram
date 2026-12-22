#include "discovery/txt_records.h"

namespace mar::discovery {

std::string CompactDeviceId(const std::string& device_id) {
  std::string out;
  for (char c : device_id) {
    if (c != ':') out.push_back(c);
  }
  return out;
}

std::string RaopInstanceName(const Config& cfg) {
  return CompactDeviceId(cfg.device_id) + "@" + cfg.device_name;
}

TxtRecord BuildAirplayTxt(const Config& cfg) {
  return {
      {"deviceid", cfg.device_id},
      {"features", cfg.features},
      {"flags", txt::kAirplayFlags},
      {"model", txt::kModel},
      {"pk", cfg.pk},
      {"pi", cfg.pi},
      {"pw", "false"},  // no AirPlay password (the setting was never implemented; removed in 2.0)
      {"srcvers", txt::kSourceVersion},
      {"vv", txt::kVv},
  };
}

TxtRecord BuildRaopTxt(const Config& cfg) {
  return {
      {"txtvers", "1"},
      {"ch", "2"},
      {"cn", "0,1,2,3"},
      {"da", "true"},
      {"et", "0,3,5"},
      {"vv", txt::kVv},
      {"ft", cfg.features},
      {"am", txt::kModel},
      {"md", "0,1,2"},
      {"rhd", "5.6.0.0"},
      {"pw", "false"},  // no AirPlay password (the setting was never implemented; removed in 2.0)
      {"sf", "0x4"},
      {"sr", "44100"},
      {"ss", "16"},
      {"sv", "false"},
      {"tp", "UDP"},
      {"vs", txt::kSourceVersion},
      {"vn", "65537"},
      {"pk", cfg.pk},
  };
}

std::string EncodeTxt(const TxtRecord& rec) {
  std::string out;
  for (const auto& [k, v] : rec) {
    std::string entry = k + "=" + v;
    if (entry.size() > 255) entry.resize(255);
    out.push_back(static_cast<char>(entry.size()));
    out += entry;
  }
  return out;
}

size_t TxtWireSize(const TxtRecord& rec) {
  size_t n = 0;
  for (const auto& [k, v] : rec) n += 1 + k.size() + 1 + v.size();
  return n;
}

}  // namespace mar::discovery
