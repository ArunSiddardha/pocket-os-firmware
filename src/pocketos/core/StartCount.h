#pragma once
#include <cstdint>

// Counts starts that end in a crash, in memory that survives a reset. No hardware calls, so it is tested on the Mac.
namespace pocketos {

struct StartCount {
  static constexpr uint32_t MAGIC = 0x504F5332;
  static constexpr uint8_t MAX_FAILURES = 3;
  // A run counts as good only after this long. Longer after a crash, because the crash report screen comes first.
  static constexpr uint32_t STABLE_MS = 2 * 60 * 1000;
  static constexpr uint32_t STABLE_AFTER_CRASH_MS = 10 * 60 * 1000;

  uint32_t magic;
  uint8_t failures;
  uint8_t running;  // set while a crash would count
  uint8_t timedOut;
  uint8_t afterCrash;

  // Returns true when the other firmware should take over.
  bool start(const bool crashed) {
    if (magic != MAGIC || failures > MAX_FAILURES) *this = {MAGIC, 0, 0, 0, 0};
    afterCrash = running && (crashed || timedOut);
    if (afterCrash) failures++;
    timedOut = 0;
    running = 1;
    if (failures < MAX_FAILURES) return false;
    failures = 0;
    return true;
  }
  void uptime(const uint32_t ms) {
    if (!running || ms < (afterCrash ? STABLE_AFTER_CRASH_MS : STABLE_MS)) return;
    failures = 0;
    running = 0;
  }
  // Sleep or a hand-over. The failures so far still count.
  void stop() { running = 0; }
};

}  // namespace pocketos
