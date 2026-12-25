#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace reflash::host {

/// Turns wall-clock time into movie frames.
///
/// A movie plays at its declared frame rate no matter how often the host is
/// woken up: a browser fires requestAnimationFrame at display rate (which can be
/// 19 Hz on a software rasteriser or 144 Hz on a gaming monitor), neither of
/// which is the 30 fps the timeline wants. Stepping once per wake-up makes the
/// movie run at the wake-up rate, so this turns elapsed milliseconds into a
/// number of steps and buffers the remainder.
class FrameClock {
 public:
  explicit FrameClock(double fps) : frame_ms_(fps > 0.0 ? 1000.0 / fps : 0.0) {}

  /// Largest number of frames a single wake-up may advance: after a stall
  /// (tab in the background, a breakpoint, a slow first frame) the movie must
  /// not fast-forward through seconds of animation.
  static constexpr int kMaxStepsPerWake = 4;

  /// Frames to advance for `delta_ms` of elapsed time.
  int steps(double delta_ms) {
    if (frame_ms_ <= 0.0) {
      return 0;
    }
    if (!(delta_ms > 0.0)) {
      delta_ms = 0.0;
    }
    pending_ms_ += delta_ms;
    int steps = 0;
    while (pending_ms_ >= frame_ms_ && steps < kMaxStepsPerWake) {
      pending_ms_ -= frame_ms_;
      ++steps;
    }
    if (pending_ms_ >= frame_ms_) {
      // Still behind: drop the backlog instead of playing it back later.
      pending_ms_ = std::fmod(pending_ms_, frame_ms_);
    }
    return steps;
  }

  double frameMs() const noexcept { return frame_ms_; }
  double pendingMs() const noexcept { return pending_ms_; }

 private:
  double frame_ms_{0.0};
  double pending_ms_{0.0};
};

/// Decides how much audio to hand the sound device on each wake-up.
///
/// The device consumes samples in real time while a movie produces them per
/// frame, so production has to be tied to elapsed time, not to frames or
/// wake-ups: a host that wakes up slower than the frame rate starves the device
/// (audible crackle) and one that wakes up faster runs ahead of it (growing
/// latency). This keeps a small cushion queued and never lets the queue grow
/// past `maxQueueMs`.
class AudioPump {
 public:
  AudioPump(int sample_rate, int channels)
      : rate_(sample_rate), channels_(channels) {}

  /// Cushion kept queued so a late wake-up does not starve the device.
  static constexpr double kPrefillMs = 120.0;
  /// Hard limit: beyond this the device is behind and we drop, not stack.
  static constexpr double kMaxQueueMs = 240.0;
  /// Granularity of one mix() call.
  static constexpr std::size_t kGranule = 441;  // 10 ms at 44.1 kHz

  /// Sample frames to mix now, given how many are already queued.
  ///
  /// Returns 0 when the device is running behind (its queue is at the cap) or
  /// when less than one granule of audio is due. The caller mixes exactly the
  /// returned number of sample frames and hands them to the device.
  std::size_t want(double delta_ms, std::size_t queued) {
    if (!(delta_ms > 0.0)) {
      delta_ms = 0.0;
    }
    debt_ += static_cast<double>(rate_) * delta_ms / 1000.0;
    if (!primed_) {
      // Fill the cushion before the device starts pulling, so the first late
      // wake-up does not immediately underrun.
      primed_ = true;
      debt_ = std::max(debt_, static_cast<double>(framesFor(kPrefillMs)));
    }
    const auto max_queued = framesFor(kMaxQueueMs);
    if (queued >= max_queued) {
      // The device is not draining: forget the backlog so audio and video stay
      // in step instead of drifting apart.
      debt_ = 0.0;
      return 0;
    }
    if (debt_ < static_cast<double>(kGranule)) {
      return 0;
    }
    const auto room = max_queued - queued;
    // Everything that is due, bounded by the room left in the device queue.
    const auto take = std::min<std::size_t>({static_cast<std::size_t>(debt_), room});
    debt_ -= static_cast<double>(take);
    return take;
  }

  std::size_t framesFor(double ms) const {
    return static_cast<std::size_t>(std::llround(static_cast<double>(rate_) * ms / 1000.0));
  }
  double pendingSamples() const noexcept { return debt_; }
  int rate() const noexcept { return rate_; }
  int channels() const noexcept { return channels_; }

 private:
  int rate_{0};
  int channels_{1};
  double debt_{0.0};
  bool primed_{false};
};

}  // namespace reflash::host
