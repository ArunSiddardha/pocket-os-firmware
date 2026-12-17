#include <HalPowerManager.h>
#include <HalStorage.h>
#include <esp_heap_caps.h>

#include <algorithm>
#include <utility>

#include "Apps.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "pocketos/core/Alerts.h"
#include "pocketos/core/BootGuard.h"
#include "pocketos/core/Config.h"
#include "pocketos/net/Bridge.h"
#include "pocketos/ui/Icons.h"
#include "pocketos/ui/PocketList.h"
#include "util/ButtonNavigator.h"

namespace pocketos {
namespace {
constexpr const char* SNAPSHOT = "/v1/snapshot";
constexpr time_t STALE_SECONDS = 2 * 60;
constexpr int SIDE = 24;
constexpr int COLUMNS = 2;
constexpr int ROWS = 4;
constexpr int GRID_TOP = 322;
constexpr int GRID_BOTTOM = 792;
constexpr int CLEAN_EVERY = 12;
constexpr size_t MAX_AGENDA = 3;

std::string count(const int n, const char* what) { return n ? std::to_string(n) + " " + what : std::string(); }

// The day at the top, then every app as a large icon. Two columns keep every target large.
class PocketHome final : public Activity {
  enum Item { Chats, Briefing, Tasks, Notes, Articles, Files, Books, Music, Prompter, Jobs, Settings, ITEMS, NewVersion };
  struct Entry {
    Item item;
    const char* label;
    const uint8_t* icon;
    Screen (*open)(GfxRenderer&, MappedInputManager&);
  };
  static constexpr Entry ENTRIES[] = {
#ifndef POCKETOS_WITHOUT_CHATS
      {Chats, "Claude", icons::Chats, chatsApp},
#endif
#ifndef POCKETOS_WITHOUT_BRIEFING
      {Briefing, "Briefing", icons::Briefing, briefingApp},
#endif
#ifndef POCKETOS_WITHOUT_TASKS
      {Tasks, "Tasks", icons::Tasks, tasksApp},
#endif
#ifndef POCKETOS_WITHOUT_NOTES
      {Notes, "Notes", icons::Notes, notesApp},
#endif
      {Books, "Books", icons::Books, nullptr},
#ifndef POCKETOS_WITHOUT_ARTICLES
      {Articles, "Articles", icons::Articles, articlesApp},
#endif
#ifndef POCKETOS_WITHOUT_FILES
      {Files, "Files", icons::Files, filesApp},
#endif
#ifndef POCKETOS_WITHOUT_MUSIC
      {Music, "Spotify", icons::Music, musicApp},
#endif
#ifndef POCKETOS_WITHOUT_PROMPTER
      {Prompter, "Prompter", icons::Prompter, prompterApp},
#endif
#ifndef POCKETOS_WITHOUT_JOBS
      {Jobs, "Mac jobs", icons::Jobs, jobsApp},
#endif
      {Settings, "Settings", icons::Settings, settingsApp},
  };
  static constexpr int COUNT = sizeof(ENTRIES) / sizeof(ENTRIES[0]);
  struct Box {
    int x, y, w, h;
    bool has(const int px, const int py) const { return px >= x && px < x + w && py >= y && py < y + h; }
  };
  struct Agenda {
    std::string lead, text;
    Item opens;
  };

  std::string badges[ITEMS];
  std::string day, date, note;
  std::vector<Agenda> agenda;
  Update update;
  std::string failedVersion;  // an update that did not start, so it is not offered here again
  bool haveData = false;
  int selected = -1;  // shown only once a button is used
  int paints = 0;
  uint32_t ticket = 0;
  uint32_t statusTicket = 0;

 public:
  PocketHome(GfxRenderer& renderer, MappedInputManager& mappedInput) : Activity("PocketHome", renderer, mappedInput) {}

  bool isHomeActivity() const override { return true; }
  bool preventAutoSleep() override { return ticket != 0 || (config().stayOn && config().alertsOn && config().paired()); }

  void onEnter() override {
    Activity::onEnter();
    config().load();
    checkLastUpdate();
    static bool started = false;  // the first time after a start, so the Mac learns which version runs
    refresh(!std::exchange(started, true));
    requestUpdate();
  }

  void onExit() override {
    Bridge::get().cancel(ticket);
    Bridge::get().cancel(statusTicket);
    Activity::onExit();
  }

  void loop() override {
    Reply reply;
    if (Bridge::get().poll(ticket, reply)) {
      ticket = 0;
      JsonDocument doc;
      if (!reply.ok()) {
        setNote(reply.error);
      } else if (deserializeJson(doc, reply.body)) {
        setNote("The Mac sent an answer this reader cannot read.");
      } else {
        show(doc);
        for (const char* path : {"/v1/sessions", "/v1/tasks", "/v1/notes", "/v1/briefing", "/v1/files"}) {
          Bridge::get().prefetch(path);
        }
        if (!statusTicket) reportStatus();
      }
    }
    if (Bridge::get().poll(statusTicket, reply)) statusTicket = 0;
    if (!ticket && alerts::takeNews()) refresh(true);
    static bool cleared = false;  // once after each start
    if (!cleared && bootguard::settled()) {
      cleared = true;
      RenderLock lock(*this);
      clearLeftovers();
    }

    if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
      refresh(true);
      return;
    }
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
      if (selected >= 0) open(selected);
      return;
    }
    int x = 0;
    int y = 0;
    if (mappedInput.wasScreenTapped(x, y)) {
      for (int i = 0; i < COUNT; i++) {
        if (boxOf(i).has(x, y)) {
          open(i);
          return;
        }
      }
      for (size_t i = 0; i < agenda.size(); i++) {
        if (!agendaBox(i).has(x, y)) continue;
        if (agenda[i].opens == NewVersion) {
          startActivityForResult(updateScreen(renderer, mappedInput, update), [](const ActivityResult&) {});
          return;
        }
        for (int e = 0; e < COUNT; e++) {
          if (ENTRIES[e].item == agenda[i].opens) {
            open(e);
            return;
          }
        }
      }
      return;
    }
    ButtonNavigator::onNextPress([this] { select(ButtonNavigator::nextIndex(selected, COUNT)); });
    ButtonNavigator::onPreviousPress(
        [this] { select(selected < 0 ? COUNT - 1 : ButtonNavigator::previousIndex(selected, COUNT)); });
  }

  void render(RenderLock&&) override {
    const auto& metrics = UITheme::getInstance().getMetrics();
    const int width = renderer.getScreenWidth();
    renderer.clearScreen();
    GUI.drawHeader(renderer, Rect{0, metrics.topPadding, width, metrics.headerHeight}, nullptr, nullptr, false);

    renderer.drawText(NOTOSANS_18_FONT_ID, SIDE, 46, day.empty() ? "Pocket OS" : day.c_str(), true, EpdFontFamily::BOLD);
    if (!date.empty()) {
      renderer.drawText(UI_12_FONT_ID, SIDE, 46 + renderer.getLineHeight(NOTOSANS_18_FONT_ID), date.c_str());
    }
    const int lineHeight = renderer.getLineHeight(UI_12_FONT_ID);
    for (size_t i = 0; i < agenda.size(); i++) {
      const Box b = agendaBox(i);
      const int y = b.y + (b.h - lineHeight) / 2;
      renderer.drawText(UI_12_FONT_ID, SIDE, y, agenda[i].lead.c_str(), true, EpdFontFamily::BOLD);
      const int lead = renderer.getTextWidth(UI_12_FONT_ID, agenda[i].lead.c_str(), EpdFontFamily::BOLD) + 12;
      const std::string text = renderer.truncatedText(UI_12_FONT_ID, agenda[i].text.c_str(), width - 2 * SIDE - lead);
      renderer.drawText(UI_12_FONT_ID, SIDE + lead, y, text.c_str());
    }
    if (agenda.empty() && haveData) renderer.drawText(UI_12_FONT_ID, SIDE, 152, "Nothing is waiting for you.");
    int noteY = GRID_TOP - 14;
    const auto lines = renderer.wrappedText(UI_10_FONT_ID, note.c_str(), width - 2 * SIDE, 2);
    noteY -= static_cast<int>(lines.size()) * renderer.getLineHeight(UI_10_FONT_ID);
    for (const auto& line : lines) {
      renderer.drawText(UI_10_FONT_ID, SIDE, noteY, line.c_str());
      noteY += renderer.getLineHeight(UI_10_FONT_ID);
    }
    renderer.fillRect(SIDE, GRID_TOP - 6, width - 2 * SIDE, 2);

    for (int i = 0; i < COUNT; i++) {
      const Entry& entry = ENTRIES[i];
      const Box b = boxOf(i);
      drawIcon48(renderer, entry.icon, b.x + SIDE, b.y + (b.h - ICON_PX) / 2);
      const std::string& badge = badges[entry.item];
      const int x = b.x + SIDE + ICON_PX + 16;
      int y = b.y + (b.h - lineHeight - (badge.empty() ? 0 : renderer.getLineHeight(UI_10_FONT_ID))) / 2;
      renderer.drawText(UI_12_FONT_ID, x, y, entry.label, true, EpdFontFamily::BOLD);
      if (!badge.empty()) {
        y += lineHeight;
        const std::string shown = renderer.truncatedText(UI_10_FONT_ID, badge.c_str(), b.x + b.w - x - 8);
        renderer.drawText(UI_10_FONT_ID, x, y, shown.c_str());
      }
      if (i == selected) renderer.drawRoundedRect(b.x + 4, b.y + 4, b.w - 8, b.h - 8, 2, 8, true);
    }
    const bool clean = ++paints >= CLEAN_EVERY;
    if (clean) paints = 0;
    renderer.displayBuffer(clean ? HalDisplay::HALF_REFRESH : HalDisplay::FAST_REFRESH);
  }

 private:
  Box boxOf(const int index) const {
    const int w = renderer.getScreenWidth() / COLUMNS;
    const int h = (GRID_BOTTOM - GRID_TOP) / std::max(ROWS, (COUNT + COLUMNS - 1) / COLUMNS);
    return {index % COLUMNS * w, GRID_TOP + index / COLUMNS * h, w, h};
  }
  Box agendaBox(const size_t i) const { return {0, 136 + static_cast<int>(i) * 44, renderer.getScreenWidth(), 44}; }

  void select(const int index) {
    {
      RenderLock lock(*this);
      selected = index;
    }
    requestUpdate();
  }

  // Left by an update just before it restarts. If this is not that version, the reader went back by itself.
  void checkLastUpdate() {
    RenderLock lock(*this);
    if (!Storage.exists(TRIED_FILE) || !Storage.readFileToString("POCKET", TRIED_FILE, 32, failedVersion)) return;
    if (VERSION != "Pocket OS " + failedVersion) return;
    failedVersion.clear();
    Storage.remove(TRIED_FILE);
    if (Storage.exists("/.pocketos/update.bin")) Storage.remove("/.pocketos/update.bin");
  }

  void setNote(std::string text) {
    if (text == note) return;
    {
      RenderLock lock(*this);
      note = std::move(text);
    }
    requestUpdate();
  }

  void open(const int index) {
    const Entry& entry = ENTRIES[index];
    if (entry.item == Books) {
      Bridge::get().release();  // the reader's own screens use Wi-Fi themselves
      activityManager.goHome(HomeMenuItem::FILE_BROWSER);
      return;
    }
    startActivityForResult(entry.open(renderer, mappedInput), [this](const ActivityResult&) { refresh(Bridge::get().takeChanged()); });
  }

  void refresh(const bool force) {
    if (!config().paired()) {
      setNote("Open Settings to connect this reader to your Mac.");
      return;
    }
    // Going back and forth between screens should not switch Wi-Fi on each time.
    std::string body;
    time_t when = 0;
    JsonDocument doc;
    const time_t now = time(nullptr);
    if (Bridge::cached(SNAPSHOT, body, when) && !deserializeJson(doc, body)) {
      show(doc);
      if (!force && now >= when && now - when < STALE_SECONDS) return;
    } else {
      setNote("Loading from the Mac");
    }
    Bridge::get().cancel(ticket);
    ticket = Bridge::get().send("GET", SNAPSHOT, {}, Bridge::Keep::Answer);
  }

  void show(const JsonDocument& doc) {
    const JsonVariantConst sessions = doc["sessions"];
    const int waiting = sessions["waiting"] | 0;
    const int due = doc["tasks_due"] | 0;
    const int running = doc["jobs_running"] | 0;
    const bool chat = doc["can_chat"] | false;
    const bool hubOk = doc["hub_ok"] | true;
    {
      RenderLock lock(*this);
      haveData = true;
      day = doc["day"] | "";
      date = doc["date"] | "";
      badges[Chats] = waiting ? count(waiting, "waiting") : count(sessions["working"] | 0, "working");
      badges[Tasks] = due ? count(due, "due") : count(doc["tasks_open"] | 0, "open");
      badges[Jobs] = running ? count(running, "running") : count(doc["jobs_queued"] | 0, "queued");
      badges[Files] = count(doc["files"] | 0, "on the Mac");
      agenda.clear();
      const JsonVariantConst offer = doc["update"];
      update = {offer["version"] | "", offer["id"] | "", offer["size"] | 0u};
      if (!update.id.empty() && isNewer(update.version) && update.version != failedVersion) {
        agenda.push_back({"Update", "Tap to install version " + update.version, NewVersion});
      }
      const JsonVariantConst event = doc["next_event"];
      if (!event.isNull()) {
        const std::string when = event["day"] | "";
        agenda.push_back({(when == "today" ? "" : when + " ") + (event["time"] | ""), event["title"] | "", Briefing});
      }
      const std::string asking = doc["waiting_title"] | "";
      if (!asking.empty()) agenda.push_back({"Claude asks", asking, Chats});
      const std::string task = doc["due_title"] | "";
      if (!task.empty()) agenda.push_back({"Due", task, Tasks});
      if (agenda.size() > MAX_AGENDA) agenda.resize(MAX_AGENDA);
      note = !failedVersion.empty() ? "Pocket OS " + failedVersion + " did not start, so this version is back."
             : hubOk ? std::string("Updated at ") + (doc["generated"] | "") : "The Feynix Hub on the Mac is not answering.";
      const std::string away = doc["away"].is<const char*>() ? doc["away"].as<std::string>() : config().away;
      if (chat != config().macAllowsChat || away != config().away) {
        config().macAllowsChat = chat;
        config().away = away;
        config().save();
      }
    }
    requestUpdate();
  }

  // Lets `pocketctl devices` show the battery and free memory.
  void reportStatus() {
    JsonDocument doc;
    doc["firmware"] = VERSION;
    doc["battery"] = std::min<int>(powerManager.getBatteryPercentage(), 100);
    doc["heap"] = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    doc["psram"] = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    std::string body;
    serializeJson(doc, body);
    statusTicket = Bridge::get().send("POST", "/v1/device/status", body);
  }
};
}  // namespace

Screen homeScreen(GfxRenderer& renderer, MappedInputManager& mappedInput) {
  return std::make_unique<PocketHome>(renderer, mappedInput);
}
}  // namespace pocketos
