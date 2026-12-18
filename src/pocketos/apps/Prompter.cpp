#ifndef POCKETOS_WITHOUT_PROMPTER
#include <ArduinoJson.h>

#include <algorithm>
#include <atomic>
#include <cstring>

#include "Apps.h"
#include "fontIds.h"
#include "pocketos/net/Bridge.h"
#include "pocketos/ui/PocketList.h"
#include "util/ButtonNavigator.h"

// A teleprompter. The Mac draws the pages; they are all loaded before the first is shown, so Wi-Fi may drop after that.
namespace pocketos {
namespace {
constexpr const char* PATH = "/v1/prompter";
constexpr const char* SAVED = "/local/prompter";  // the choices, kept beside the saved answers
constexpr size_t PAGE_BYTES = 800 * 480 / 8;
constexpr unsigned long HEAD_START_MS = 3000;  // time to look up after starting
constexpr unsigned long BAR_STEP_MS = 1000;    // the bar for the page's time moves at most this often
constexpr unsigned long BAR_LAST_MS = 700;     // and not just before a turn, which would have to wait for it
constexpr int BAR_STEPS = 20;

struct Choice {
  const char *id, *label;
};
constexpr Choice SIZES[] = {{"small", "Small"}, {"medium", "Medium"}, {"large", "Large"}, {"huge", "Huge"}};
constexpr Choice STANDS[] = {
    {"upright", "Upright"}, {"sideways", "Sideways"}, {"upside-down", "Upside down"}, {"other-side", "Sideways, other way"}};
constexpr Choice STYLES[] = {{"page", "Whole page"}, {"page", "Line by line"}, {"few", "A few words"}};
enum Style { WholePage, LineByLine, FewWords };
constexpr GfxRenderer::Orientation FACING[] = {GfxRenderer::Portrait, GfxRenderer::LandscapeCounterClockwise,
                                               GfxRenderer::PortraitInverted, GfxRenderer::LandscapeClockwise};
constexpr int SLOWEST = 80;
constexpr int FASTEST = 240;

struct Setup {
  int size = 1;  // Medium
  int stand = 0;
  bool mirror = false;
  bool byItself = false;  // a tap turns the page, at his own pace
  int speed = 140;  // words a minute
  int style = WholePage;

  void load() {
    std::string body;
    time_t when = 0;
    JsonDocument doc;
    if (!Bridge::cached(SAVED, body, when) || deserializeJson(doc, body)) return;
    // Choices saved before 0.1.11 knew no Small size, and had Line by line and Large as defaults. Those defaults become
    // Whole page and Medium, which fit more words; a size picked on purpose stays.
    const int v = doc["v"] | 1;
    const bool before = v < 2;
    const int saved = doc["size"] | 1;
    size = std::clamp(before ? (saved == 1 ? 1 : saved + 1) : saved, 0, 3);
    stand = std::clamp(doc["stand"] | 0, 0, 3);
    mirror = doc["mirror"] | false;
    byItself = v >= 3 && (doc["by_itself"] | false);  // before 0.1.12 it ran by itself unless he changed that
    style = before ? WholePage : std::clamp(doc["style"] | 0, 0, 2);
    speed = std::clamp(doc["speed"] | 140, SLOWEST, FASTEST);
  }
  void save() const {
    JsonDocument doc;
    doc["v"] = 3;
    doc["size"] = size;
    doc["stand"] = stand;
    doc["mirror"] = mirror;
    doc["by_itself"] = byItself;
    doc["speed"] = speed;
    doc["style"] = style;
    std::string body;
    serializeJson(doc, body);
    Bridge::store(SAVED, body, time(nullptr));
  }
};

class PromptScreen final : public Activity {
  const std::string path, query;
  Setup& setup;
  std::vector<std::string> pictures;
  std::vector<int> words;
  std::vector<std::vector<int>> parts;  // letters in each line, or in each band of a few words
  int lineTop = 0;
  int lineStep = 0;
  size_t part = 0;
  bool inStep = false;  // the next part's time runs on from the last one, not from its paint
  std::string note = "Loading from the Mac";
  uint32_t ticket = 0;
  size_t page = 0;
  bool ready = false;
  bool running = false;
  bool clean = true;  // the next paint clears the whole screen
  unsigned long turnAt = 0;
  std::atomic<bool> painted{false};
  unsigned long extra = 0;
  bool waiting = false;  // a part is on its way to the screen
  int barStep = 0;       // how much of the page's time is gone, on pages that do not move by lines
  bool barOnly = false;  // the next paint only moves the bar

 public:
  PromptScreen(GfxRenderer& renderer, MappedInputManager& mappedInput, const std::string& id, Setup& setup)
      : Activity("PocketPrompt", renderer, mappedInput),
        path(std::string(PATH) + "/" + id),
        query(std::string("?size=") + SIZES[setup.size].id + "&stand=" + STANDS[setup.stand].id +
              "&style=" + STYLES[setup.style].id + (setup.mirror ? "&mirror=1" : "")),
        setup(setup) {}

  bool preventAutoSleep() override { return !ready ? ticket != 0 : true; }

  void onEnter() override {
    Activity::onEnter();
    ticket = Bridge::get().send("GET", path + query);
    requestUpdate();
  }
  void onExit() override {
    Bridge::get().cancel(ticket);
    Activity::onExit();
  }

  void loop() override {
    Reply reply;
    if (Bridge::get().poll(ticket, reply)) {
      ticket = 0;
      loaded(reply);
    }
    if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
      finish();
      return;
    }
    if (!ready) return;
    if (painted.exchange(false)) {
      // A page's time starts when it can be read. Within a page the time runs on, or every repaint would slow him down.
      const unsigned long now = millis();
      const bool onTime = inStep && turnAt && now - turnAt < 1500;
      turnAt = (onTime ? turnAt : now) + extra + partTime();
      waiting = false;
      inStep = false;
      extra = 0;
    }
    if (running && timedBar() && turnAt && !waiting) {
      const unsigned long whole = partTime();
      const long left = static_cast<long>(turnAt - millis());
      const long gone = static_cast<long>(whole) - left;
      const int now = gone > 0 ? static_cast<int>(gone / barStepTime(whole)) : 0;
      if (now > barStep && left > static_cast<long>(BAR_LAST_MS)) {
        {
          RenderLock lock(*this);
          barStep = now;
          barOnly = true;
        }
        requestUpdate();
      }
    }
    if (running && setup.byItself && turnAt && !waiting && static_cast<long>(millis() - turnAt) >= 0) {
      if (part + 1 < shownParts()) {
        step(1);
      } else if (page + 1 < pictures.size()) {
        turn(1);
      } else {
        run(false);
      }
      return;
    }
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
      run(!running);
      return;
    }
    int x = 0;
    int y = 0;
    if (mappedInput.wasScreenTapped(x, y)) {
      const int across = along(x, y);
      if (!setup.byItself) {  // by hand: one line, a few words or a page on, at his own pace
        byHand(across < 30 ? -1 : 1);
      } else if (across < 30) {
        turn(-1);
      } else if (across >= 70 || !setup.byItself) {
        turn(1);
      } else {
        run(!running);
      }
      return;
    }
    if (!running && setup.byItself) {
      const auto swipe = mappedInput.wasSwipe();
      if (swipe == MappedInputManager::SwipeDir::Up || swipe == MappedInputManager::SwipeDir::Right) faster(10);
      if (swipe == MappedInputManager::SwipeDir::Down || swipe == MappedInputManager::SwipeDir::Left) faster(-10);
    }
    ButtonNavigator::onNextPress([this] { setup.byItself ? turn(1) : byHand(1); });
    ButtonNavigator::onPreviousPress([this] { setup.byItself ? turn(-1) : byHand(-1); });
  }

  void render(RenderLock&&) override {
    const auto before = renderer.getOrientation();
    if (ready) {
      if (setup.style == FewWords) {
        showBand();
      } else {
        memcpy(renderer.getFrameBuffer(), pictures[page].data(), PAGE_BYTES);
      }
      renderer.setOrientation(FACING[setup.stand]);
      if (setup.style == LineByLine && lineStep) {  // in the margin, beside the line to read now
        const int x = setup.mirror ? renderer.getScreenWidth() - 11 : 2;
        renderer.fillRect(x, lineTop + static_cast<int>(part) * lineStep + 6, 9, lineStep - 8);
      }
      if (running && setup.byItself && setup.style != FewWords) {
        const int x = barLeft();
        const int y = renderer.getScreenHeight() - BAR_UP;
        const int wide = renderer.getScreenWidth() - BAR_ROOM;
        const int full = wide * gone() / 1000;
        renderer.fillRect(x, y + 4, wide, 2);
        if (full > 0) renderer.fillRect(setup.mirror ? x + wide - full : x, y, full, 10);
      }
      if (!running && setup.byItself) {
        const int y = renderer.getScreenHeight() - 34;
        const std::string speed = "Paused, " + std::to_string(setup.speed) + " words a min";
        // The page number is on the right, or on the left of a mirrored page.
        const int x = setup.mirror ? renderer.getScreenWidth() - 54 - renderer.getTextWidth(UI_12_FONT_ID, speed.c_str()) : 22;
        renderer.fillRect(x, y + 2, 7, 22);
        renderer.fillRect(x + 13, y + 2, 7, 22);
        renderer.drawText(UI_12_FONT_ID, x + 32, y, speed.c_str());
      }
    } else {
      renderer.clearScreen();
      int y = renderer.getScreenHeight() / 2 - 40;
      for (const auto& line : renderer.wrappedText(UI_12_FONT_ID, note.c_str(), renderer.getScreenWidth() - 48, 4)) {
        renderer.drawText(UI_12_FONT_ID, 24, y, line.c_str());
        y += renderer.getLineHeight(UI_12_FONT_ID);
      }
    }
    if (ready && barOnly && !clean) {  // the page and its clock stay as they are
      barOnly = false;
      renderer.displayWindow(barLeft(), renderer.getScreenHeight() - BAR_UP, renderer.getScreenWidth() - BAR_ROOM, 10);
      renderer.setOrientation(before);
      return;
    }
    barOnly = false;
    renderer.setOrientation(before);
    renderer.displayBuffer(ready && clean ? HalDisplay::HALF_REFRESH : HalDisplay::FAST_REFRESH);
    if (ready) {
      clean = false;
      painted = true;
    }
  }

 private:
  // How far along a tap is from the page's left edge, in percent. Taps come in upright coordinates.
  int along(const int x, const int y) const {
    const int right = x * 100 / renderer.getScreenWidth();
    const int down = y * 100 / renderer.getScreenHeight();
    switch (setup.stand) {
      case 1:
        return down;
      case 2:
        return 99 - right;
      case 3:
        return 99 - down;
      default:
        return right;
    }
  }

  // The bar lies at the foot of the page, beside the page number. A mirrored page has its number on the left.
  static constexpr int BAR_UP = 23;
  static constexpr int BAR_ROOM = 172;
  int barLeft() const { return setup.mirror ? BAR_ROOM - 22 : 22; }

  // Line by line the bar moves with the lines. A page without them has only its clock.
  bool timedBar() const { return setup.byItself && setup.style != FewWords && shownParts() < 2; }

  static unsigned long barStepTime(const unsigned long whole) { return std::max(BAR_STEP_MS, whole / BAR_STEPS); }

  // How much of the page's time is gone, in thousandths.
  int gone() const {
    if (timedBar()) return std::min(1000ul, barStep * barStepTime(partTime()) * 1000 / std::max(1ul, partTime()));
    int before = 0;
    int all = 0;
    for (size_t i = 0; i < parts[page].size(); i++) {
      all += parts[page][i];
      if (i < part) before += parts[page][i];
    }
    return before * 1000 / std::max(1, all);
  }

  void byHand(const int by) { setup.style == WholePage ? turn(by) : step(by); }

  size_t shownParts() const { return setup.style == WholePage || page >= parts.size() ? 1 : parts[page].size(); }

  // How long the part on the screen takes to say: its share of the page's words, by its letters.
  unsigned long partTime() const {
    const unsigned long whole = words[page] * 60000ul / setup.speed;
    if (shownParts() < 2) return whole;
    unsigned long letters = 0;
    for (const int n : parts[page]) letters += n;
    return std::max(300ul, whole * parts[page][part] / std::max(1ul, letters));
  }

  // Copies one band of the page to the middle of an empty screen. Bands lie across the panel's bytes when the reader
  // stands upright and along its rows when it lies on its side.
  void showBand() {
    constexpr int ROW = 100;
    uint8_t* to = renderer.getFrameBuffer();
    const auto* from = reinterpret_cast<const uint8_t*>(pictures[page].data());
    memset(to, 0xFF, PAGE_BYTES);
    const bool backwards = setup.stand == 2 || setup.stand == 3;
    if (setup.stand == 0 || setup.stand == 2) {
      constexpr int BAND_BYTES = 25;  // bytes, 200 pixels
      const int band = backwards ? 3 - static_cast<int>(part) : static_cast<int>(part);
      for (int y = 0; y < 480; y++) memcpy(to + y * ROW + 37, from + y * ROW + band * BAND_BYTES, BAND_BYTES);
    } else {
      constexpr int BAND_ROWS = 160;
      const int band = backwards ? 2 - static_cast<int>(part) : static_cast<int>(part);
      memcpy(to + BAND_ROWS * ROW, from + band * BAND_ROWS * ROW, BAND_ROWS * ROW);
    }
  }

  void say(std::string text) {
    {
      RenderLock lock(*this);
      note = std::move(text);
    }
    requestUpdate();
  }

  void loaded(Reply& reply) {
    if (!reply.ok()) {
      say(reply.error.empty() ? "The Mac did not send the script." : reply.error);
      return;
    }
    if (words.empty()) {
      JsonDocument doc;
      if (deserializeJson(doc, reply.body)) return say("The Mac sent an answer this reader cannot read.");
      for (JsonVariantConst n : doc["words"].as<JsonArrayConst>()) words.push_back(std::max(1, n | 1));
      if (words.empty()) return say("This script has no text.");
      for (JsonVariantConst p : doc["parts"].as<JsonArrayConst>()) {
        auto& one = parts.emplace_back();
        for (JsonVariantConst n : p.as<JsonArrayConst>()) one.push_back(std::max(1, n | 1));
        if (one.empty()) one.push_back(1);
      }
      lineTop = doc["top"] | 0;
      lineStep = doc["step"] | 0;
      if (parts.size() != words.size()) return say("The Mac sent an answer this reader cannot read.");
      pictures.reserve(words.size());
    } else if (reply.body.size() != PAGE_BYTES) {
      return say("A page did not arrive whole. Go back and start again.");
    } else {
      pictures.push_back(std::move(reply.body));
    }
    if (pictures.size() < words.size()) {
      ticket = Bridge::get().send("GET", path + "/" + std::to_string(pictures.size()) + query);
      if (pictures.size() % 10 == 9) {
        say("Loading page " + std::to_string(pictures.size() + 1) + " of " + std::to_string(words.size()));
      }
      return;
    }
    {
      RenderLock lock(*this);
      ready = true;
      if (setup.byItself) {  // Start means start. The first paint is the slow one, and the head start follows it
        running = true;
        extra = HEAD_START_MS;
      }
    }
    requestUpdate();
  }

  void run(const bool go) {
    if (!setup.byItself) return;
    {
      RenderLock lock(*this);
      running = go;
      clean = !go;  // the slow paint that clears old traces never comes while he is reading
      if (go) extra = HEAD_START_MS;
      painted = false;
      inStep = false;
      turnAt = 0;
      barStep = 0;
      barOnly = false;
    }
    requestUpdate();
  }

  void step(const int by) {
    const int next = static_cast<int>(part) + by;
    if (next < 0 || next >= static_cast<int>(shownParts())) {
      const int target = static_cast<int>(page) + by;
      if (target < 0 || target >= static_cast<int>(pictures.size())) return;
      turn(by);
      if (by < 0) {
        RenderLock lock(*this);
        part = shownParts() - 1;
      }
      return;
    }
    {
      RenderLock lock(*this);
      part = next;
      painted = false;
      barOnly = false;
      inStep = waiting = true;
    }
    requestUpdate();
  }

  void turn(const int by) {
    const int next = static_cast<int>(page) + by;
    if (next < 0 || next >= static_cast<int>(pictures.size())) return;
    {
      RenderLock lock(*this);
      page = next;
      part = 0;
      painted = false;
      barStep = 0;
      barOnly = false;
      inStep = setup.style == FewWords && running;  // no new page to take in, so the pace goes on
      waiting = true;
      if (!inStep) turnAt = 0;
    }
    requestUpdate();
  }

  void faster(const int by) {
    {
      RenderLock lock(*this);
      setup.speed = std::clamp(setup.speed + by, SLOWEST, FASTEST);
    }
    setup.save();
    requestUpdate();
  }
};

// The choices for one script. A tap changes a row to its next value.
class PromptSetup final : public PocketList {
  const std::string id, name;
  Setup setup;

 public:
  PromptSetup(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string id, std::string name)
      : PocketList("PocketPromptSetup", "Teleprompter", renderer, mappedInput), id(std::move(id)), name(std::move(name)) {}

  void onEnter() override {
    PocketList::onEnter();
    setup.load();
    showRows();
  }

 protected:
  void activateIndex(const int index) override {
    app.clearTapFlash();
    switch (index) {
      case 0:
        startActivityForResult(std::make_unique<PromptScreen>(renderer, mappedInput, id, setup),
                               [this](const ActivityResult&) { showRows(); });
        return;
      case 1:
        setup.style = (setup.style + 1) % 3;
        break;
      case 2:
        setup.size = (setup.size + 1) % 4;
        break;
      case 3:
        setup.stand = (setup.stand + 1) % 4;
        break;
      case 4:
        setup.mirror = !setup.mirror;
        break;
      case 5:
        setup.byItself = !setup.byItself;  // "Moves on": by itself, or when he taps
        break;
      case 6:
        setup.speed = setup.speed >= 200 ? 100 : setup.speed / 10 * 10 + 10;
        break;
      default:
        return;
    }
    setup.save();
    showRows();
  }

 private:
  void showRows() {
    std::vector<Row> next;
    next.push_back({.label = "Start", .subtitle = name});
    next.push_back({.label = "Follow", .value = STYLES[setup.style].label, .section = "How it looks"});
    next.push_back({.label = "Text size", .value = SIZES[setup.size].label});
    next.push_back({.label = "Reader stands", .value = STANDS[setup.stand].label});
    next.push_back({.label = "Mirrored, for glass", .toggle = true, .checked = setup.mirror});
    next.push_back({.label = "Moves on", .value = setup.byItself ? "By itself" : "When I tap", .section = "Pace"});
    if (setup.byItself) next.push_back({.label = "Words a minute", .value = std::to_string(setup.speed)});
    setRows(std::move(next));
    setNote(setup.byItself ? "It runs by itself after Start. Tap the middle to pause, and the sides to turn a page. Swipe while paused to change the speed."
                           : "Tap anywhere to move on, or the left side to go back. The side buttons do the same.");
  }
};

class ScriptList final : public PocketList {
  std::vector<std::pair<std::string, std::string>> scripts;

 public:
  ScriptList(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : PocketList("PocketScripts", "Teleprompter", renderer, mappedInput) {}

  void onEnter() override {
    PocketList::onEnter();
    fetch(PATH);
  }

 protected:
  void onData(JsonDocument& doc) override {
    std::vector<Row> next;
    scripts.clear();
    for (JsonVariantConst item : doc["items"].as<JsonArrayConst>()) {
      scripts.emplace_back(item["id"] | "", item["name"] | "");
      next.push_back({.label = scripts.back().second, .value = item["about"] | ""});
    }
    setRows(std::move(next));
    if (scripts.empty()) setNote("Put a script in the Pocket Files folder on your Mac. Text, Markdown and Word files work.");
  }

  void activateIndex(const int index) override {
    app.clearTapFlash();
    startActivityForResult(std::make_unique<PromptSetup>(renderer, mappedInput, scripts[index].first, scripts[index].second),
                           [](const ActivityResult&) {});
  }
};
}  // namespace

Screen prompterApp(GfxRenderer& renderer, MappedInputManager& mappedInput) {
  return std::make_unique<ScriptList>(renderer, mappedInput);
}
}  // namespace pocketos
#endif
