#pragma once
#include <atomic>
#include <cstdint>
#include <mutex>

namespace mar::sync {

// Single A/V clock.
//
// The protocol layer gives every audio and video packet the sender's timestamp (remote, ns) and
// UxPlay's conversion of it to local time through the NTP timing exchange (ntp_local, ns). Both
// streams are converted with one shared remote->local offset, so lip sync is preserved.
//
// The offset follows UxPlay's NTP estimate instead of being frozen at the first packet: the NTP
// offset typically converges only after the first few exchanges (observed: 1.65 s off for the
// first ~15 s), and a frozen anchor would keep that error for the whole session. Small changes are
// slewed in (1/32 per packet); a difference beyond kStepThresholdNs is applied at once (a step).
class MediaClock {
 public:
  static constexpr std::int64_t kStepThresholdNs = 30'000'000;

  // Local wall clock in ns since the Unix epoch (same base as the protocol layer).
  static std::int64_t NowNs();

  // Converts a remote timestamp to local time. ntp_local_ns is UxPlay's NTP-based conversion of the
  // same timestamp (0 when NTP is not synchronized yet; the first packet then anchors to "now").
  std::int64_t ToLocal(std::uint64_t remote_ns, std::uint64_t ntp_local_ns = 0);

  // Shifts the offset by hand (tests / manual correction).
  void Adjust(std::int64_t delta_ns);

  // Forgets the anchor; the next packet re-anchors (new session or stream reset).
  void Reset();

  bool anchored() const { return anchored_.load(); }
  std::int64_t offset_ns() const;
  // Number of offset steps (> kStepThresholdNs) since Reset, and the size of the last one.
  std::uint64_t steps() const { return steps_.load(); }
  std::int64_t last_step_ns() const { return last_step_.load(); }

  // Extra playout delay the video pipeline currently needs on top of the configured latency.
  // Audio adds the same delay so lip sync holds. Only 0..kMaxSharedExtraDelayNs is shared.
  static constexpr std::int64_t kMaxSharedExtraDelayNs = 500'000'000;
  void SetAvExtraDelay(std::int64_t ns);
  std::int64_t av_extra_delay_ns() const { return extra_delay_.load(); }

 private:
  mutable std::mutex mu_;
  std::int64_t offset_ = 0;  // guarded by mu_
  std::atomic<bool> anchored_{false};
  std::atomic<std::uint64_t> steps_{0};
  std::atomic<std::int64_t> last_step_{0};
  std::atomic<std::int64_t> extra_delay_{0};
};

}  // namespace mar::sync
