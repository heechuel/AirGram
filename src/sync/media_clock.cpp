#include "sync/media_clock.h"

#include <windows.h>

#include <cstdlib>

namespace mar::sync {

std::int64_t MediaClock::NowNs() {
  FILETIME ft;
  GetSystemTimePreciseAsFileTime(&ft);
  ULARGE_INTEGER u;
  u.LowPart = ft.dwLowDateTime;
  u.HighPart = ft.dwHighDateTime;
  return static_cast<std::int64_t>((u.QuadPart - 116444736000000000ULL) * 100ULL);
}

std::int64_t MediaClock::ToLocal(std::uint64_t remote_ns, std::uint64_t ntp_local_ns) {
  const auto remote = static_cast<std::int64_t>(remote_ns);
  std::lock_guard lock(mu_);
  if (ntp_local_ns != 0) {
    const std::int64_t desired = static_cast<std::int64_t>(ntp_local_ns) - remote;
    if (!anchored_.load()) {
      offset_ = desired;
      anchored_ = true;
    } else {
      const std::int64_t diff = desired - offset_;
      if (std::llabs(diff) > kStepThresholdNs) {
        offset_ = desired;  // NTP converged / clock jump: follow at once
        last_step_ = diff;
        ++steps_;
      } else {
        offset_ += diff / 32;  // slew small NTP corrections
      }
    }
  } else if (!anchored_.load()) {
    offset_ = NowNs() - remote;  // no NTP yet: assume the first packet is due now
    anchored_ = true;
  }
  return remote + offset_;
}

void MediaClock::Adjust(std::int64_t delta_ns) {
  std::lock_guard lock(mu_);
  offset_ += delta_ns;
}

std::int64_t MediaClock::offset_ns() const {
  std::lock_guard lock(mu_);
  return offset_;
}

void MediaClock::Reset() {
  std::lock_guard lock(mu_);
  anchored_ = false;
  offset_ = 0;
  steps_ = 0;
  last_step_ = 0;
  extra_delay_ = 0;
}

void MediaClock::SetAvExtraDelay(std::int64_t ns) {
  extra_delay_ = (ns > 0 && ns <= kMaxSharedExtraDelayNs) ? ns : 0;
}

}  // namespace mar::sync
