#include <ArduinoJson.h>
#include <HalGPIO.h>
#include <HalPowerManager.h>
#include <HalStorage.h>

#include "Apps.h"
#include "pocketos/core/BootGuard.h"
#include "pocketos/core/Config.h"
#include "pocketos/ui/PagedText.h"

namespace pocketos {
namespace {
constexpr const char* FILE_PATH = "/.pocketos/update.bin";
constexpr int MIN_BATTERY = 30;

// Copies a new version from the Mac, installs it in the other slot and restarts. Opening this screen is the go-ahead,
// except when CrossPoint would be lost: then it asks.
class UpdateScreen final : public PagedText {
  const Update update;
  uint32_t copy = 0;
  int shown = 0;
  bool asking = false;
  bool stored = false;  // on the card: install on the next pass, after its screen is painted

 public:
  UpdateScreen(GfxRenderer& renderer, MappedInputManager& mappedInput, Update update)
      : PagedText("PocketUpdate", "Update", renderer, mappedInput), update(std::move(update)) {}

  bool preventAutoSleep() override { return copy != 0 || stored; }

  void onEnter() override {
    PagedText::onEnter();
    if (powerManager.getBatteryPercentage() < MIN_BATTERY && !gpio.isUsbConnected()) {
      say("Charge the reader first", "An update needs at least 30% battery.");
      return;
    }
    if (bootguard::other() == bootguard::Other::CrossPoint) {
      asking = true;
      say("Install Pocket OS " + update.version + "?",
          "This replaces CrossPoint on this reader. From then on, the version you have now is kept as the way back.\n\n"
          "Your books and settings stay. CrossPoint can be installed again from the SD card, in Reader settings.");
      setActions({"Not now", "Update"});
      return;
    }
    start();
  }

  void onExit() override {
    Bridge::get().cancel(copy);
    PagedText::onExit();
  }

 protected:
  void tick() override {
    if (stored) {
      stored = false;
      install();
      return;
    }
    Reply reply;
    if (Bridge::get().poll(copy, reply)) {
      copy = 0;
      if (!reply.ok()) {
        fail(reply.error.empty() ? "The update did not arrive." : reply.error);
        return;
      }
      say("Installing Pocket OS " + update.version, "Keep the reader on. It restarts by itself.");
      setNote("");
      stored = true;
      return;
    }
    if (!copy || !update.size) return;
    const int percent = static_cast<int>(100ull * Bridge::get().received() / update.size);
    if (percent < shown + 20) return;
    shown = percent;
    setNote(std::to_string(percent) + "% copied");
  }

  void onAction(const int index) override {
    if (index == 0) {
      finish();
      return;
    }
    asking = false;
    setActions({});
    start();
  }

 private:
  void say(std::string heading, std::string text) { setContent({{std::move(heading), std::move(text)}}); }

  void fail(std::string why) {
    say("Pocket OS " + update.version + " was not installed", std::move(why));
    setNote("");
    setActions({"Close", "Try again"});
  }

  void start() {
    shown = 0;
    say("Getting Pocket OS " + update.version, "Press Back to stop. Nothing has changed so far.");
    copy = Bridge::get().download("/v1/files/" + update.id, FILE_PATH);
  }

  void install() {
    requestUpdateAndWait();
    Bridge::get().release();
    {
      RenderLock lock(*this);
      writeSafely(TRIED_FILE, update.version);
    }
    const char* why = bootguard::install(
        FILE_PATH,
        [](const int percent, void* self) {
          auto* screen = static_cast<UpdateScreen*>(self);
          {
            RenderLock lock(*screen);
            screen->note = percent < 100 ? std::to_string(percent) + "% installed" : "Restarting";
          }
          screen->requestUpdate(true);
        },
        this);
    {
      RenderLock lock(*this);
      Storage.remove(TRIED_FILE);
    }
    fail(why);
  }
};
}  // namespace

Update storedUpdate() {
  std::string body;
  time_t when = 0;
  JsonDocument doc;
  if (!Bridge::cached("/v1/snapshot", body, when) || deserializeJson(doc, body)) return {};
  const JsonVariantConst offer = doc["update"];
  Update u{offer["version"] | "", offer["id"] | "", offer["size"] | 0u};
  return !u.id.empty() && isNewer(u.version) ? u : Update{};
}

Screen updateScreen(GfxRenderer& renderer, MappedInputManager& mappedInput, Update update) {
  return std::make_unique<UpdateScreen>(renderer, mappedInput, std::move(update));
}
}  // namespace pocketos
