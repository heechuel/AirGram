#include <cstdio>
#include <cstdlib>
#include <string>

#include "discovery/txt_records.h"

namespace {
int g_failures = 0;
void Check(bool cond, const char* what) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}
std::string Get(const mar::discovery::TxtRecord& r, const std::string& key) {
  for (const auto& [k, v] : r)
    if (k == key) return v;
  return "<missing>";
}
}  // namespace

int main() {
  mar::Config cfg;
  cfg.device_name = "GRAM AirPlay";
  cfg.device_id = "AA:BB:CC:DD:EE:FF";
  cfg.pk = std::string(64, 'a');
  cfg.pi = "00000000-0000-0000-0000-000000000000";

  using namespace mar::discovery;
  Check(CompactDeviceId(cfg.device_id) == "AABBCCDDEEFF", "compact device id");
  Check(RaopInstanceName(cfg) == "AABBCCDDEEFF@GRAM AirPlay", "raop instance name");

  auto airplay = BuildAirplayTxt(cfg);
  Check(Get(airplay, "deviceid") == "AA:BB:CC:DD:EE:FF", "airplay deviceid");
  Check(Get(airplay, "features") == "0x5A7FFEE6,0x0", "airplay features");
  Check(Get(airplay, "model") == "AppleTV3,2", "airplay model");
  Check(Get(airplay, "pk").size() == 64, "airplay pk length");
  Check(Get(airplay, "pw") == "false", "airplay pw default");

  auto raop = BuildRaopTxt(cfg);
  Check(Get(raop, "ft") == Get(airplay, "features"), "raop ft matches features");
  Check(Get(raop, "am") == "AppleTV3,2", "raop model");

  for (const auto* rec : {&airplay, &raop}) {
    for (const auto& [k, v] : *rec) Check(1 + k.size() + 1 + v.size() <= 255, "entry <= 255 bytes");
    Check(TxtWireSize(*rec) < 1300, "record fits one mDNS packet");
  }


  if (g_failures == 0) std::puts("txt_records_test: all checks passed");
  return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
