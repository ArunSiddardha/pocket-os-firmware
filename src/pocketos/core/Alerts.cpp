#include "Alerts.h"

#include <ArduinoJson.h>

#include <algorithm>
#include <deque>
#include <string_view>
#include <utility>

#include "Config.h"
#include "fontIds.h"
#include "pocketos/apps/Apps.h"
#include "pocketos/net/Bridge.h"

namespace pocketos::alerts {
namespace {
constexpr unsigned long ASK_MS = 20000;
constexpr unsigned long SHOW_MS = 8000;
// Not on a list of songs, where it would slide under the finger, nor on a script, a chat, a question or a keyboard: the strip would cover what is being read or typed.
constexpr std::string_view SCREENS[] = {"PocketHome",  "PocketMusic",
                                        "PocketFiles", "PocketTasks", "PocketNotes", "PocketNote",      "PocketBriefing"};

struct Alert {
  std::string title, text;
  bool chat = false;
  bool update = false;  // Home shows it, so a tap only closes the strip
};
std::deque<Alert> waiting;
uint32_t ticket = 0;
unsigned long askedAt = 0;
bool asked = false;
bool news = false;

class Strip final : public Activity {
  static constexpr int LEFT = 12, TOP = 12, HEIGHT = 116;
  const Alert alert;
  unsigned long since = 0;

 public:
  Strip(GfxRenderer& renderer, MappedInputManager& mappedInput, Alert alert)
      : Activity("PocketAlert", renderer, mappedInput), alert(std::move(alert)) {}

  void onEnter() override {
    Activity::onEnter();
    since = millis();
    requestUpdate();
  }

  void loop() override {
    int x = 0;
    int y = 0;
    if (mappedInput.wasScreenTapped(x, y)) {
      if (millis() - since < 1200) return;  // meant for the screen below
      if (y >= TOP + HEIGHT) {
        finish();
        return;
      }
      Screen next;
#ifndef POCKETOS_WITHOUT_CHATS
      if (alert.chat) next = chatsApp(renderer, mappedInput);
#endif
#ifndef POCKETOS_WITHOUT_FILES
      if (!alert.chat && !alert.update) next = filesApp(renderer, mappedInput);
#endif
      if (next) {
        startActivityForResult(std::move(next), [](const ActivityResult&) { finish(); });
      } else {
        finish();
      }
      return;
    }
    if (millis() - since > SHOW_MS || mappedInput.wasReleased(MappedInputManager::Button::Back) ||
        mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
      finish();
    }
  }

  // Drawn over the screen below, which is still in the frame buffer.
  void render(RenderLock&&) override {
    const int width = renderer.getScreenWidth() - 2 * LEFT;
    renderer.fillRect(LEFT, TOP, width, HEIGHT, false);
    renderer.drawRoundedRect(LEFT, TOP, width, HEIGHT, 3, 10, true);
    int y = TOP + 18;
    renderer.drawText(UI_12_FONT_ID, LEFT + 20, y, alert.title.c_str(), true, EpdFontFamily::BOLD);
    y += renderer.getLineHeight(UI_12_FONT_ID) + 4;
    const std::string text = renderer.truncatedText(UI_12_FONT_ID, alert.text.c_str(), width - 40);
    renderer.drawText(UI_12_FONT_ID, LEFT + 20, y, text.c_str());
    renderer.displayBuffer(HalDisplay::FAST_REFRESH);
  }
};
}  // namespace

std::unique_ptr<Activity> tick(const std::string& screen, GfxRenderer& renderer, MappedInputManager& mappedInput) {
  if (std::find(std::begin(SCREENS), std::end(SCREENS), screen) == std::end(SCREENS)) return nullptr;
  if (!config().alertsOn || !config().paired()) {
    waiting.clear();
    return nullptr;
  }
  Reply reply;
  if (Bridge::get().poll(ticket, reply)) {
    ticket = 0;
    JsonDocument doc;
    if (reply.ok() && !deserializeJson(doc, reply.body)) {
      for (JsonVariantConst item : doc["items"].as<JsonArrayConst>()) {
        const std::string kind = item["kind"] | "";
        waiting.push_back({item["title"] | "", item["text"] | "", kind == "chat", kind == "update"});
      }
      news |= !waiting.empty();
    }
  } else if (ticket && !Bridge::get().expects(ticket)) {
    ticket = 0;  // Wi-Fi was given to another screen meanwhile
  }
  if (!ticket && (!asked || millis() - askedAt > ASK_MS)) {
    asked = true;
    askedAt = millis();
    ticket = Bridge::get().send("GET", "/v1/alerts");
  }
  if (waiting.empty()) return nullptr;
  Alert next = std::move(waiting.front());
  waiting.pop_front();
  if (!waiting.empty()) next.text = "And " + std::to_string(waiting.size()) + " more. " + next.text;
  waiting.clear();  // one strip, not a row of them
  return std::make_unique<Strip>(renderer, mappedInput, std::move(next));
}

bool takeNews() { return std::exchange(news, false); }

}  // namespace pocketos::alerts
