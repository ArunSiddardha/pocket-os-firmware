#include <HalStorage.h>

#include "Apps.h"
#include "activities/network/WifiSelectionActivity.h"
#include "pocketos/ui/Confirm.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "pocketos/core/BootGuard.h"
#include "pocketos/core/Config.h"
#include "pocketos/ui/PocketList.h"

namespace pocketos {
namespace {

class SettingsScreen final : public PocketList {
  enum Item { Pair, Forget, Sending, Alerts, StayOn, Install, Wifi, Reader, GoBack };
  std::vector<Item> items;
  uint32_t pairTicket = 0;
  Update update;

 public:
  SettingsScreen(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : PocketList("PocketSettings", "Settings", renderer, mappedInput) {}

  void onEnter() override {
    PocketList::onEnter();
    update = storedUpdate();
    showRows();
  }

  bool preventAutoSleep() override { return pairTicket != 0; }

 protected:
  void tick() override {
    Reply reply;
    if (!Bridge::get().poll(pairTicket, reply)) return;
    pairTicket = 0;
    JsonDocument doc;
    if (!reply.ok() || deserializeJson(doc, reply.body)) {
      setNote(reply.error.empty() ? "Pairing failed." : reply.error);
      return;
    }
    bool saved;
    {
      RenderLock lock(*this);
      config().token = doc["token"] | "";
      config().macAllowsChat = doc["can_chat"] | false;
      saved = config().save();
    }
    setNote(saved ? "Connected to your Mac." : "Connected, but the SD card could not be written.");
    showRows();
  }

  void activateIndex(const int index) override {
    app.clearTapFlash();
    switch (items[index]) {
      case Pair:
        pair();
        break;
      case Forget:
        startActivityForResult(
            std::make_unique<Confirm>(renderer, mappedInput, "Forget this Mac?",
                                                   "Tasks and notes not sent yet will be lost.", "Cancel", "Forget"),
            [this](const ActivityResult& result) {
              if (!result.isCancelled) forget();
            });
        break;
      case Sending: {
        if (!config().macAllowsChat) {
          setNote("Sending is off for this reader on the Mac. It can only be allowed there.");
          break;
        }
        {
          RenderLock lock(*this);
          config().sendingOn = !config().sendingOn;
          config().save();
        }
        showRows();
        break;
      }
      case Alerts:
      case StayOn: {
        {
          RenderLock lock(*this);
          bool& on = items[index] == Alerts ? config().alertsOn : config().stayOn;
          on = !on;
          config().save();
        }
        showRows();
        break;
      }
      case Install:
        startActivityForResult(updateScreen(renderer, mappedInput, update), [](const ActivityResult&) {});
        break;
      case Wifi:
        Bridge::get().release();
        startActivityForResult(std::make_unique<WifiSelectionActivity>(renderer, mappedInput, false),
                               [this](const ActivityResult& result) {
                                 const auto* wifi = std::get_if<WifiResult>(&result.data);
                                 setNote(!result.isCancelled && wifi && wifi->connected ? "Wi-Fi saved." : "");
                                 Bridge::get().release();  // the network is stored; switch the radio off again
                               });
        break;
      case Reader:
        Bridge::get().release();
        activityManager.goToSettings();
        break;
      case GoBack: {
        const bool crosspoint = bootguard::other() == bootguard::Other::CrossPoint;
        startActivityForResult(
            std::make_unique<Confirm>(renderer, mappedInput,
                                                   crosspoint ? "Restart into CrossPoint?" : "Go back to the previous version?",
                                                   crosspoint ? "Pocket OS stays installed. To come back, install it again from "
                                                                "CrossPoint's settings."
                                                              : "The reader restarts into the Pocket OS it had before the last "
                                                                "update. You can update again at any time.",
                                                   "Cancel", "Restart"),
            [this](const ActivityResult& result) {
              if (result.isCancelled) return;
              Bridge::get().release();
              if (!bootguard::switchToOther()) setNote("The other firmware on this reader is not usable.");
            });
        break;
      }
    }
  }

 private:
  void pair() {
    if (pairTicket) return;
    config().load();  // the card may have been changed since start-up
    if (!config().hasServer() || !Storage.exists(CA_FILE)) {
      setNote("Copy the .pocketos folder from the Mac to the SD card first.");
      return;
    }
    startActivityForResult(
        std::make_unique<KeyboardEntryActivity>(renderer, mappedInput, "6-digit code shown on the Mac", "", 7),
        [this](const ActivityResult& result) {
          const auto* typed = std::get_if<KeyboardResult>(&result.data);
          if (result.isCancelled || !typed) return;
          std::string code;
          for (const char c : typed->text) {
            if (c >= '0' && c <= '9') code += c;
          }
          if (code.size() != 6) {
            setNote("The code has 6 digits.");
            return;
          }
          JsonDocument body;
          body["code"] = code;
          body["name"] = "Xteink X4 Pro";
          std::string json;
          serializeJson(body, json);
          pairTicket = Bridge::get().send("POST", "/v1/pair", json);
          setNote("Connecting to the Mac");
        });
  }

  void forget() {
    Bridge::get().release();
    {
      RenderLock lock(*this);
      Storage.remove(CONFIG_FILE);
      if (Storage.exists(OUTBOX_FILE)) Storage.remove(OUTBOX_FILE);
      if (Storage.exists(CACHE_DIR)) Storage.removeDir(CACHE_DIR);
      config().load();
    }
    setNote("Forgotten here. Revoke this reader on the Mac too.");
    showRows();
  }

  void showRows() {
    const Config& c = config();
    std::vector<Row> next;
    items.clear();
    const auto add = [&](const Item item, Row&& row) {
      items.push_back(item);
      next.push_back(std::move(row));
    };
    if (c.paired()) {
      add(Sending, {.label = "Send messages to Claude",
                    .subtitle = c.macAllowsChat ? "" : "Off on the Mac",
                    .section = "Mac",
                    .toggle = true,
                    .checked = c.canSend()});
      add(Forget, {.label = "Forget this Mac", .subtitle = "Connected to " + c.host});
    } else {
      add(Pair, {.label = "Connect to your Mac", .subtitle = "Needs a code from the Mac", .section = "Mac"});
    }
    if (c.paired()) {
      add(Alerts, {.label = "Alerts", .subtitle = "Claude's questions and new files", .toggle = true, .checked = c.alertsOn});
      if (c.alertsOn) {
        add(StayOn, {.label = "Stay awake on Home", .subtitle = "For alerts. Uses much more battery", .toggle = true, .checked = c.stayOn});
      }
    }
    add(Wifi, {.label = "Wi-Fi", .section = "Reader"});
    add(Reader, {.label = "Reader settings", .subtitle = "Display, light, clock and books"});
    const auto other = bootguard::other();
    if (!update.id.empty()) add(Install, {.label = "Update to " + update.version, .subtitle = std::string("This is ") + VERSION});
    if (other == bootguard::Other::CrossPoint) add(GoBack, {.label = "Restart into CrossPoint"});
    if (other == bootguard::Other::PocketOs) add(GoBack, {.label = "Go back to the previous version"});
    setRows(std::move(next));
  }
};
}  // namespace

Screen settingsApp(GfxRenderer& renderer, MappedInputManager& mappedInput) {
  return std::make_unique<SettingsScreen>(renderer, mappedInput);
}
}  // namespace pocketos
