#include "BootGuard.h"

#include <Arduino.h>
#include <Logging.h>

#include <cstdlib>

#ifdef SIMULATOR

namespace pocketos::bootguard {
void begin() {}
void cardMissing() {}
void tick() {}
void beforeSleep() {}
bool settled() { return millis() > 5000; }
Other other() { return getenv("POCKET_SIM_UPDATED") ? Other::PocketOs : Other::CrossPoint; }
bool mayReplaceOther() { return false; }
const char* install(const char*, void (*progress)(int, void*), void* ctx) {
  for (int p = 0; p <= 100; p += 10) {
    progress(p, ctx);
    delay(150);
  }
  LOG_INF("GUARD", "[SIM] would restart into the new version");
  return "The simulator cannot install.";
}
bool switchToOther() { return false; }
}  // namespace pocketos::bootguard

#else

#include <Memory.h>
#include <esp_ota_ops.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <mbedtls/sha256.h>

#include "ImageCheck.h"
#include "StartCount.h"
#include "activities/RenderLock.h"
#include "network/FirmwareFlasher.h"
#include "network/OtaBootSwitch.h"

// The Arduino core otherwise confirms a fresh install before setup() has run.
extern "C" bool verifyRollbackLater() { return true; }

namespace pocketos::bootguard {
namespace {
constexpr uint64_t START_LIMIT_US = 90ull * 1000 * 1000;
constexpr unsigned long SETTLE_MS = 3000;

// Survives resets and deep sleep, not power loss, so a flat battery also clears the count.
RTC_NOINIT_ATTR StartCount count;

esp_timer_handle_t startTimer = nullptr;
bool confirmed = false;
bool noCard = false;
bool looping = false;
bool agreed = false;  // the user gave up what is in the other slot
int8_t known = -1;
unsigned long loopStart = 0;

class Sha256 {
  mbedtls_sha256_context ctx;

 public:
  Sha256() { mbedtls_sha256_init(&ctx); }
  ~Sha256() { mbedtls_sha256_free(&ctx); }
  void begin() { mbedtls_sha256_starts(&ctx, 0); }
  void add(const uint8_t* data, const size_t len) { mbedtls_sha256_update(&ctx, data, len); }
  void finish(uint8_t* out) { mbedtls_sha256_finish(&ctx, out); }
};

const esp_partition_t* otherSlot() {
  const esp_partition_t* other = esp_ota_get_next_update_partition(nullptr);
  return other && other != esp_ota_get_running_partition() ? other : nullptr;
}

ImageInfo inspectOther() {
  const esp_partition_t* other = otherSlot();
  constexpr size_t CHUNK = 8192;
  auto buf = makeUniqueNoThrow<uint8_t[]>(CHUNK);
  if (!other || !buf) return {};
  Sha256 sha;
  return checkImage(
      other->size,
      [other](const size_t at, uint8_t* out, const size_t len) {
        return esp_partition_read(other, at, out, len) == ESP_OK;
      },
      sha, buf.get(), CHUNK);
}

void stopTimer() {
  if (!startTimer) return;
  esp_timer_stop(startTimer);
  esp_timer_delete(startTimer);
  startTimer = nullptr;
}

void confirm() {
  if (confirmed) return;
  confirmed = true;
  stopTimer();
  esp_ota_img_states_t state;
  const esp_partition_t* running = esp_ota_get_running_partition();
  if (running && esp_ota_get_state_partition(running, &state) == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY) {
    const esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
    LOG_INF("GUARD", "Install confirmed: %d", static_cast<int>(err));
  }
}
}  // namespace

void begin() {
  const esp_reset_reason_t why = esp_reset_reason();
  const bool crashed = why == ESP_RST_PANIC || why == ESP_RST_INT_WDT || why == ESP_RST_TASK_WDT ||
                       why == ESP_RST_WDT || why == ESP_RST_CPU_LOCKUP;
  if (count.start(crashed)) {
    LOG_ERR("GUARD", "Too many failed starts, switching firmware");
    switchToOther();
  }
  const esp_timer_create_args_t args = {.callback =
                                            [](void*) {
                                              count.timedOut = 1;
                                              esp_restart();
                                            },
                                        .arg = nullptr,
                                        .dispatch_method = ESP_TIMER_TASK,
                                        .name = "start-guard",
                                        .skip_unhandled_events = true};
  if (esp_timer_create(&args, &startTimer) == ESP_OK) esp_timer_start_once(startTimer, START_LIMIT_US);

#if defined(POCKETOS_TEST_CRASH) && POCKETOS_TEST_CRASH == 1  // recovery drill only
  abort();
#endif
}

void cardMissing() {
  noCard = true;
  stopTimer();
  count.stop();
}

void tick() {
  if (noCard) return;
  if (!looping) {
    looping = true;
    loopStart = millis();
  }
  const unsigned long up = millis() - loopStart;
#if defined(POCKETOS_TEST_CRASH) && POCKETOS_TEST_CRASH == 2  // recovery drill only
  if (up > 10000) abort();
#endif
  count.uptime(up);
  if (confirmed || up < SETTLE_MS) return;
  RenderLock lock(RenderLock::Mode::Try);  // free only when no paint is stuck
  if (lock.ownsLock()) confirm();
}

bool settled() { return confirmed && !noCard; }

void beforeSleep() {
  if (looping && !noCard) confirm();
  count.stop();
}

Other other() {
  if (known < 0) {
    const ImageInfo info = inspectOther();
    known = static_cast<int8_t>(!info.valid || !info.crosspointX4Pro ? Other::Nothing
                                : info.pocketOs                      ? Other::PocketOs
                                                                     : Other::CrossPoint);
  }
  return static_cast<Other>(known);
}

bool mayReplaceOther() { return agreed || other() != Other::CrossPoint; }

const char* install(const char* path, void (*progress)(int percent, void* ctx), void* ctx) {
  struct Report {
    void (*progress)(int, void*);
    void* ctx;
    int shown = -1;
  } report{progress, ctx};
  agreed = true;
  const auto result = firmware_flash::flashFromSdPath(
      path,
      [](const size_t written, const size_t total, void* to) {
        auto& r = *static_cast<Report*>(to);
        const int percent = static_cast<int>(100ull * written / total);
        if (percent < r.shown + 10 && percent < 100) return;
        r.shown = percent;
        r.progress(percent, r.ctx);
      },
      &report);
  agreed = false;
  known = -1;
  if (result == firmware_flash::Result::OK) {
    count.stop();
    delay(1500);  // the last paint
    esp_restart();
  }
  LOG_ERR("GUARD", "Install failed: %s", firmware_flash::resultName(result));
  switch (result) {
    case firmware_flash::Result::ERASE_FAIL:
    case firmware_flash::Result::WRITE_FAIL:
    case firmware_flash::Result::OTADATA_FAIL:
      return "The reader could not store the new version. This version still works.";
    case firmware_flash::Result::OPEN_FAIL:
    case firmware_flash::Result::READ_FAIL:
      return "The SD card could not be read. Nothing was changed if this came at the start.";
    default:
      return "The new version did not arrive whole, so it was not installed.";
  }
}

bool switchToOther() {
  if (!inspectOther().valid || !ota_boot::switchTo(otherSlot())) return false;
  count.stop();
  delay(50);
  esp_restart();
  return true;
}

}  // namespace pocketos::bootguard

#endif
