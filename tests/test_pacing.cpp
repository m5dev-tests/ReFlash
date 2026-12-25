#include <cmath>
#include <cstddef>
#include <cstdio>

#include "host/pacing.h"

namespace {

int g_failures = 0;

void check(bool passed, const char* expression, int line) {
  if (!passed) {
    std::fprintf(stderr, "  FAIL (line %d): %s\n", line, expression);
    ++g_failures;
  }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

using reflash::host::AudioPump;
using reflash::host::FrameClock;

/// Sum of steps for a stream of wake-ups.
int totalSteps(FrameClock& clock, double delta_ms, int count) {
  int total = 0;
  for (int i = 0; i < count; ++i) {
    total += clock.steps(delta_ms);
  }
  return total;
}

void frameClockRunsAtTheMovieRateRegardlessOfWakeUps() {
  // 30 fps movie driven by a 19 Hz host (a software-rendered browser): the
  // movie must still advance 30 frames per second, not 19.
  {
    FrameClock clock{30.0};
    const auto wake_ms = 1000.0 / 19.0;
    const int steps = totalSteps(clock, wake_ms, 19);
    CHECK(steps >= 29 && steps <= 31);
  }
  // ...and by a 60 Hz host it must not run twice as fast.
  {
    FrameClock clock{30.0};
    const int steps = totalSteps(clock, 1000.0 / 60.0, 60);
    CHECK(steps == 30);
  }
  // 144 Hz display, 24 fps movie: no drift over a second.
  {
    FrameClock clock{24.0};
    const int steps = totalSteps(clock, 1000.0 / 144.0, 144);
    CHECK(steps == 24);
  }
  // Long run: 30 s of 16.7 ms wake-ups at 30 fps stays within one frame.
  {
    FrameClock clock{30.0};
    const int steps = totalSteps(clock, 16.7, 1796);
    CHECK(std::abs(steps - 898) <= 1);
  }
}

void frameClockDropsTheBacklogAfterAStall() {
  FrameClock clock{30.0};
  // One wake-up after a two-second stall must not replay 60 frames.
  const int steps = clock.steps(2000.0);
  CHECK(steps == FrameClock::kMaxStepsPerWake);
  // The leftover is not carried, so the next normal wake-up steps normally.
  CHECK(clock.pendingMs() < clock.frameMs());
  CHECK(clock.steps(1000.0 / 30.0) == 1);
}

void frameClockKeepsTheRemainder() {
  FrameClock clock{30.0};
  // Two half-frames make one frame; nothing is lost.
  CHECK(clock.steps(1000.0 / 60.0) == 0);
  CHECK(clock.steps(1000.0 / 60.0) == 1);
  // Negative or zero deltas never step and never corrupt the accumulator.
  CHECK(clock.steps(0.0) == 0);
  CHECK(clock.steps(-5.0) == 0);
  CHECK(clock.frameMs() > 33.0 && clock.frameMs() < 33.4);
}

/// A device that drains at exactly `rate` sample frames per second.
struct FakeDevice {
  int rate = 44100;
  std::size_t queued = 0;
  double clock_ms = 0.0;
  std::size_t produced = 0;

  void wake(AudioPump& pump, double delta_ms) {
    const auto mixed = pump.want(delta_ms, queued);
    queued += mixed;
    produced += mixed;
    clock_ms += delta_ms;
    const auto drained = static_cast<std::size_t>(rate * clock_ms / 1000.0);
    queued = drained >= queued ? 0 : queued - drained;
    if (drained > 0) {
      clock_ms -= 1000.0 * static_cast<double>(drained) / static_cast<double>(rate);
    }
  }
};

void audioPumpProducesRealtimeSamples() {
  // A 19 Hz host (software-rendered browser) must still feed one second of
  // audio per second: the old code produced 19/30 of it and the device starved.
  AudioPump pump{44100, 2};
  FakeDevice device;
  const auto wake_ms = 1000.0 / 19.0;
  for (int i = 0; i < 19; ++i) {
    device.wake(pump, wake_ms);
  }
  // What the device actually played is what it accepted minus what it still
  // holds: one second of audio for one second of wall-clock time.
  const auto played = device.produced - device.queued;
  CHECK(played >= 44100 - 4 * AudioPump::kGranule);
  CHECK(played <= 44100 + 4 * AudioPump::kGranule);
  // The cushion is a cushion, not a growing lead: never more than the cap.
  CHECK(device.queued <= pump.framesFor(AudioPump::kMaxQueueMs));
}

void audioPumpStaysBoundedOverALongRun() {
  // Ten seconds of a fast host: the queue must not grow without bound.
  AudioPump pump{44100, 2};
  FakeDevice device;
  for (int i = 0; i < 600; ++i) {
    device.wake(pump, 1000.0 / 60.0);
  }
  CHECK(device.queued <= pump.framesFor(AudioPump::kMaxQueueMs));
  const auto played = device.produced - device.queued;
  CHECK(played >= 44100 * 10 - 8 * AudioPump::kGranule);
  CHECK(played <= 44100 * 10 + 8 * AudioPump::kGranule);
}

void audioPumpPrefillsOnce() {
  AudioPump pump{44100, 2};
  const auto first = pump.want(0.0, 0);
  CHECK(first > 0);
  CHECK(first <= pump.framesFor(AudioPump::kPrefillMs));
  // Repeated calls with no elapsed time still only fill up to the cushion.
  std::size_t total = first;
  for (int i = 0; i < 20; ++i) {
    const auto more = pump.want(0.0, total);
    if (more == 0) {
      break;
    }
    total += more;
  }
  CHECK(total >= pump.framesFor(AudioPump::kPrefillMs) - AudioPump::kGranule);
  CHECK(total <= pump.framesFor(AudioPump::kMaxQueueMs));
  CHECK(pump.want(0.0, total) == 0);
}

void audioPumpNeverOvershootsTheQueueLimit() {
  AudioPump pump{44100, 2};
  const auto limit = pump.framesFor(AudioPump::kMaxQueueMs);
  // A device that stopped draining: no new audio, and the debt is dropped.
  CHECK(pump.want(1000.0, limit) == 0);
  CHECK(pump.pendingSamples() == 0.0);
  // With only 100 frames of room, one call can fill that room and no more.
  const auto room = std::size_t{100};
  std::size_t total = 0;
  std::size_t queued = limit - room;
  for (int i = 0; i < 40; ++i) {
    const auto more = pump.want(50.0, queued);
    total += more;
    queued += more;
  }
  CHECK(total <= room);
}

void audioPumpIgnoresZeroAndNegativeTime() {
  AudioPump pump{44100, 2};
  const auto limit = pump.framesFor(AudioPump::kMaxQueueMs);
  CHECK(pump.want(0.0, limit) == 0);
  CHECK(pump.want(-100.0, limit) == 0);
  CHECK(pump.pendingSamples() == 0.0);
  CHECK(pump.rate() == 44100);
  CHECK(pump.framesFor(1000.0) == 44100);
}

void audioPumpHandlesOtherRates() {
  AudioPump pump{48000, 2};
  CHECK(pump.framesFor(10.0) == 480);
  FakeDevice device;
  device.rate = 48000;
  for (int i = 0; i < 50; ++i) {
    device.wake(pump, 10.0);
  }
  CHECK(device.produced - device.queued >= 48000 / 2 - 4 * AudioPump::kGranule);
}

}  // namespace

int main() {
  frameClockRunsAtTheMovieRateRegardlessOfWakeUps();
  frameClockDropsTheBacklogAfterAStall();
  frameClockKeepsTheRemainder();
  audioPumpProducesRealtimeSamples();
  audioPumpStaysBoundedOverALongRun();
  audioPumpPrefillsOnce();
  audioPumpNeverOvershootsTheQueueLimit();
  audioPumpIgnoresZeroAndNegativeTime();
  audioPumpHandlesOtherRates();
  if (g_failures != 0) {
    std::fprintf(stderr, "pacing: %d failure(s)\n", g_failures);
    return 1;
  }
  std::puts("pacing: ok");
  return 0;
}
