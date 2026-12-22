#include <cstdio>
#include <cstdlib>
#include <cstdint>

#include "discovery/txt_records.h"
#include "sync/media_clock.h"

int main() {
  int failures = 0;
  auto check = [&](bool c, const char* what) {
    if (!c) {
      std::fprintf(stderr, "FAIL: %s\n", what);
      ++failures;
    }
  };

  mar::sync::MediaClock clock;
  const std::int64_t now = mar::sync::MediaClock::NowNs();
  check(now > 1700000000LL * 1000000000LL, "NowNs is Unix epoch ns");

  // First packet anchors on UxPlay's NTP conversion: remote 1_000 -> local 5_000 (offset 4_000).
  constexpr std::int64_t kMs = 1'000'000;
  check(clock.ToLocal(1000, 5000) == 5000, "anchor on NTP local time");
  check(clock.ToLocal(2000) == 6000, "packet without NTP time uses current offset");
  // Small NTP correction (3.2 ms) is slewed in, not applied at once.
  const std::int64_t slewed = clock.ToLocal(3000, 7000 + 32 * kMs / 10);
  check(slewed > 7000 && slewed < 7000 + 32 * kMs / 10, "small NTP change is slewed");
  check(clock.steps() == 0, "no step for small change");
  // NTP converges 1.65 s away (the case seen on 2026-12-07): follow it at once.
  const std::int64_t stepped = clock.ToLocal(4000, 8000 + 1650 * kMs);
  check(stepped == 8000 + 1650 * kMs, "large NTP change steps the offset");
  check(clock.steps() == 1 && clock.last_step_ns() > 1600 * kMs, "step recorded");
  // Audio and video share the offset: a later audio packet maps with the same offset.
  check(clock.ToLocal(5000) == 9000 + 1650 * kMs, "shared offset after step");
  clock.Adjust(100);
  check(clock.ToLocal(5000) == 9100 + 1650 * kMs, "adjust shifts timeline");
  clock.Reset();
  check(!clock.anchored() && clock.steps() == 0, "reset clears anchor and steps");
  check(clock.ToLocal(10, 20) == 20, "re-anchor after reset");
  // Without NTP time the first packet is due "now".
  clock.Reset();
  const std::int64_t before = mar::sync::MediaClock::NowNs();
  const std::int64_t t = clock.ToLocal(123);
  check(t >= before && t <= mar::sync::MediaClock::NowNs(), "no-NTP anchor uses now");

  // Shared A/V extra delay: only plausible positive values reach audio.
  clock.SetAvExtraDelay(120'000'000);
  check(clock.av_extra_delay_ns() == 120'000'000, "extra delay shared");
  clock.SetAvExtraDelay(-5'000'000);
  check(clock.av_extra_delay_ns() == 0, "negative extra delay not shared");
  clock.SetAvExtraDelay(4'500'000'000LL);
  check(clock.av_extra_delay_ns() == 0, "implausible extra delay not shared");
  clock.SetAvExtraDelay(50'000'000);
  clock.Reset();
  check(clock.av_extra_delay_ns() == 0, "reset clears extra delay");

  // TXT wire encoding: length byte + "key=value".
  mar::discovery::TxtRecord rec = {{"a", "1"}, {"bb", ""}};
  const std::string wire = mar::discovery::EncodeTxt(rec);
  check(wire.size() == 1 + 3 + 1 + 3, "txt wire size");
  check(wire[0] == 3 && wire.substr(1, 3) == "a=1", "txt entry 1");
  check(wire[4] == 3 && wire.substr(5, 3) == "bb=", "txt entry 2");

  if (!failures) std::puts("media_clock_test: all checks passed");
  return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
