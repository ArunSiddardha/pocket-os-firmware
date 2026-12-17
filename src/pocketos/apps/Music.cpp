#ifndef POCKETOS_WITHOUT_MUSIC
#include <ArduinoJson.h>

#include <algorithm>

#include "Apps.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "pocketos/net/Bridge.h"
#include "pocketos/ui/Icons.h"
#include "pocketos/ui/PocketList.h"
#include "util/ButtonNavigator.h"

namespace pocketos {
namespace {
constexpr const char* PATH = "/v1/media";
constexpr int SIDE = 24;
constexpr int COVER = 256;  // pixels a side, as the Mac sends it
constexpr size_t COVER_BYTES = COVER * COVER / 8;
constexpr unsigned long POLL_MS = 2000;
constexpr unsigned long WATCH_MS = 2 * 60 * 1000;  // then the screen stops asking, so Wi-Fi can switch off

// What was on the screen last, so that opening it again shows something at once.
struct Last {
  std::string title, artist, player, cover, coverId, device;
  bool playing = false;
  int volume = -1;
} last;

// What plays next. A tap skips ahead to that song.
class QueueList final : public PocketList {
  std::vector<std::string> uris;
  std::string wanted, playing;
  uint32_t playTicket = 0;

 public:
  QueueList(GfxRenderer& renderer, MappedInputManager& mappedInput) : PocketList("PocketQueue", "Queue", renderer, mappedInput) {}
  void onEnter() override {
    PocketList::onEnter();
    fetch(std::string(PATH) + "/queue", false);
  }
  void onExit() override {
    Bridge::get().cancel(playTicket);
    PocketList::onExit();
  }

 protected:
  void onData(JsonDocument& doc) override {
    std::vector<Row> next;
    uris.clear();
    for (JsonVariantConst item : doc["items"].as<JsonArrayConst>()) {
      uris.emplace_back(item["uri"] | "");
      next.push_back({.label = item["title"] | "", .subtitle = item["artist"] | ""});
    }
    setRows(std::move(next));
    if (rows.empty()) {
      setNote("Nothing is waiting to play.");
    } else if (!playing.empty()) {
      setNote("Playing " + playing);
    }
  }
  void tick() override {
    Reply reply;
    if (!Bridge::get().poll(playTicket, reply)) return;
    playTicket = 0;
    if (!reply.ok()) {
      setNote(reply.error);
      return;
    }
    playing = wanted;
    fetch(std::string(PATH) + "/queue", false);  // the songs before it have gone
    setNote("Playing " + playing);
  }
  void activateIndex(const int index) override {
    app.clearTapFlash();
    if (playTicket || index >= static_cast<int>(uris.size())) return;
    if (uris[index].empty()) {
      setNote("Spotify cannot play this one from here.");
      return;
    }
    JsonDocument body;
    body["op_id"] = Bridge::newOpId();
    body["song"] = uris[index];
    body["place"] = index;
    std::string json;
    serializeJson(body, json);
    playTicket = Bridge::get().send("POST", std::string(PATH) + "/jump", json);
    wanted = rows[index].label;
    setNote("Starting " + wanted);
  }
};

// The songs of one playlist. A tap plays that song and carries on from there. The list stays open.
class SongList final : public PocketList {
  const std::string id, name;
  std::vector<std::string> uris;
  std::string wanted;
  uint32_t playTicket = 0;

 public:
  SongList(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string id, std::string name)
      : PocketList("PocketSongs", "", renderer, mappedInput), id(std::move(id)), name(std::move(name)) {}
  const char* headerTitle() const override { return name.c_str(); }
  void onEnter() override {
    PocketList::onEnter();
    setRows({{.label = "Play the playlist"}});
    fetch(std::string(PATH) + "/playlists/" + id);
  }
  void onExit() override {
    Bridge::get().cancel(playTicket);
    PocketList::onExit();
  }

 protected:
  void onData(JsonDocument& doc) override {
    std::vector<Row> next = {{.label = "Play the playlist"}};
    uris.clear();
    for (JsonVariantConst item : doc["items"].as<JsonArrayConst>()) {
      uris.emplace_back(item["uri"] | "");
      next.push_back({.label = item["title"] | "", .subtitle = item["artist"] | ""});
    }
    setRows(std::move(next));
    setNote(doc["note"] | "");
  }
  void tick() override {
    Reply reply;
    if (!Bridge::get().poll(playTicket, reply)) return;
    playTicket = 0;
    if (!reply.ok()) {
      setNote(reply.error);
      return;
    }
    setNote("Playing " + wanted);
  }
  void activateIndex(const int index) override {
    app.clearTapFlash();
    if (playTicket) return;
    JsonDocument body;
    body["op_id"] = Bridge::newOpId();
    body["playlist"] = id;
    if (index > 0) body["song"] = uris[index - 1];
    std::string json;
    serializeJson(body, json);
    playTicket = Bridge::get().send("POST", std::string(PATH) + "/play", json);
    wanted = index > 0 ? rows[index].label : name;
    setNote("Starting " + wanted);
  }
};

// Where Spotify plays: the Mac, or anything else that is signed in and on.
class DeviceList final : public PocketList {
  std::vector<std::string> ids;
  uint32_t moveTicket = 0;

 public:
  DeviceList(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : PocketList("PocketDevices", "Play on", renderer, mappedInput) {}
  void onEnter() override {
    PocketList::onEnter();
    fetch(std::string(PATH) + "/devices", false);
  }
  void onExit() override {
    Bridge::get().cancel(moveTicket);
    PocketList::onExit();
  }

 protected:
  void onData(JsonDocument& doc) override {
    std::vector<Row> next;
    ids.clear();
    for (JsonVariantConst item : doc["items"].as<JsonArrayConst>()) {
      ids.emplace_back(item["id"] | "");
      next.push_back({.label = item["name"] | "", .value = item["on"] | false ? "In use" : item["kind"] | ""});
    }
    const bool alone = ids.size() < 2;
    setRows(std::move(next));
    setNote(alone ? "To see a phone or tablet here, open Spotify on it." : "");
  }
  void tick() override {
    Reply reply;
    if (!Bridge::get().poll(moveTicket, reply)) return;
    moveTicket = 0;
    if (reply.ok()) {
      finish();
    } else {
      setNote(reply.error);
    }
  }
  void activateIndex(const int index) override {
    app.clearTapFlash();
    if (moveTicket || index >= static_cast<int>(ids.size())) return;
    JsonDocument body;
    body["op_id"] = Bridge::newOpId();
    body["id"] = ids[index];
    std::string json;
    serializeJson(body, json);
    moveTicket = Bridge::get().send("POST", std::string(PATH) + "/device", json);
    setNote("Moving the music to " + rows[index].label);
  }
};

class Playlists final : public PocketList {
  std::vector<std::pair<std::string, std::string>> lists;

 public:
  Playlists(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : PocketList("PocketPlaylists", "Playlists", renderer, mappedInput) {}
  void onEnter() override {
    PocketList::onEnter();
    fetch(std::string(PATH) + "/playlists");
  }

 protected:
  void onData(JsonDocument& doc) override {
    std::vector<Row> next;
    lists.clear();
    for (JsonVariantConst item : doc["items"].as<JsonArrayConst>()) {
      lists.emplace_back(item["id"] | "", item["name"] | "");
      const int songs = item["count"] | 0;
      next.push_back({.label = lists.back().second, .value = songs ? std::to_string(songs) : std::string()});
    }
    setRows(std::move(next));
    if (lists.empty()) setNote("There are no playlists in your Spotify library.");
  }
  void activateIndex(const int index) override {
    app.clearTapFlash();
    startActivityForResult(std::make_unique<SongList>(renderer, mappedInput, lists[index].first, lists[index].second),
                           [](const ActivityResult&) {});
  }
};

// Controls Spotify on the Mac or another device. The reader has no speaker.
class MusicScreen final : public Activity {
  struct Control {
    const char* action;
    const uint8_t* icon;
    int x, y, w, h;
    const char* label;
  };
  static constexpr Control CONTROLS[] = {
      {"previous", icons::Previous, 24, 520, 128, 104, nullptr}, {"playpause", icons::Play, 176, 520, 128, 104, nullptr},
      {"next", icons::Next, 328, 520, 128, 104, nullptr},        {"quieter", icons::Quieter, 24, 648, 96, 80, nullptr},
      {"louder", icons::Louder, 360, 648, 96, 80, nullptr},      {nullptr, nullptr, 24, 738, 136, 50, "Playlists"},
      {nullptr, nullptr, 172, 738, 136, 50, "Queue"},            {nullptr, nullptr, 320, 738, 136, 50, "Device"},
  };
  static constexpr int COUNT = sizeof(CONTROLS) / sizeof(CONTROLS[0]);
  static constexpr int PLAYLISTS = 5;
  static constexpr int QUEUE = 6;

  std::string device;  // what plays, when it is not the Mac
  std::string title, artist, player, note = "Loading from the Mac";
  bool playing = false;
  int volume = -1;
  int selected = -1;
  int paints = 0;
  uint32_t ticket = 0;
  std::string cover, coverId;  // one bit a pixel, 1 for black
  uint32_t coverTicket = 0;
  bool acting = false;
  bool wasPlaying = false;  // before the press that is under way
  int wasVolume = -1;
  unsigned long lastInput = 0;
  unsigned long lastAsk = 0;

 public:
  MusicScreen(GfxRenderer& renderer, MappedInputManager& mappedInput) : Activity("PocketMusic", renderer, mappedInput) {}

  void onEnter() override {
    Activity::onEnter();
    lastInput = millis();
    if (!last.player.empty()) {
      RenderLock lock(*this);
      title = last.title;
      artist = last.artist;
      player = last.player;
      cover = last.cover;
      coverId = last.coverId;
      device = last.device;
      playing = last.playing;
      volume = last.volume;
      note.clear();
    }
    if (!coverId.empty() && cover.empty()) askCover();
    ask();
    requestUpdate();
  }
  void onExit() override {
    Bridge::get().cancel(ticket);
    Bridge::get().cancel(coverTicket);
    last = {title, artist, player, cover, coverId, device, playing, volume};
    Activity::onExit();
  }

  void loop() override {
    Reply reply;
    if (Bridge::get().poll(ticket, reply)) {
      ticket = 0;
      if (acting && !reply.ok()) {  // take back what act() showed early
        RenderLock lock(*this);
        playing = wasPlaying;
        volume = wasVolume;
      }
      acting = false;
      show(reply);
    }
    if (Bridge::get().poll(coverTicket, reply)) {
      coverTicket = 0;
      if (reply.ok() && reply.body.size() == COVER_BYTES) {
        {
          RenderLock lock(*this);
          cover = std::move(reply.body);
        }
        requestUpdate();
      }
    }
    if (!ticket && millis() - lastAsk > POLL_MS && millis() - lastInput < WATCH_MS) ask();
    if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
      finish();
      return;
    }
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
      act(selected < 0 ? 1 : selected);
      return;
    }
    int x = 0;
    int y = 0;
    if (mappedInput.wasScreenTapped(x, y)) {
      for (int i = 0; i < COUNT; i++) {
        const Control& c = CONTROLS[i];
        if (x >= c.x && x < c.x + c.w && y >= c.y && y < c.y + c.h && !hidden(i)) act(i);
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
    GUI.drawHeader(renderer, Rect{0, metrics.topPadding, width, metrics.headerHeight},
                   device.empty() ? "Spotify" : ("Spotify on " + device).c_str());
    int y = metrics.topPadding + metrics.headerHeight + 12;
    if (!coverId.empty()) {  // its place stays free while it loads, so the text does not jump
      drawCover((width - COVER) / 2, y);
      y += COVER + 12;
    } else if (!player.empty()) {
      y += 28;
      renderer.drawText(UI_10_FONT_ID, SIDE, y, playing ? (device.empty() ? "Playing on the Mac" : "Playing") : "Paused");
      y += renderer.getLineHeight(UI_10_FONT_ID) + 12;
    }
    for (const auto& line : renderer.wrappedText(NOTOSANS_18_FONT_ID, title.c_str(), width - 2 * SIDE, coverId.empty() ? 3 : note.empty() ? 2 : 1, EpdFontFamily::BOLD)) {
      renderer.drawText(NOTOSANS_18_FONT_ID, SIDE, y, line.c_str(), true, EpdFontFamily::BOLD);
      y += renderer.getLineHeight(NOTOSANS_18_FONT_ID);
    }
    y += 6;
    for (const auto& line : renderer.wrappedText(UI_12_FONT_ID, artist.c_str(), width - 2 * SIDE, coverId.empty() ? 2 : 1)) {
      renderer.drawText(UI_12_FONT_ID, SIDE, y, line.c_str());
      y += renderer.getLineHeight(UI_12_FONT_ID);
    }
    for (const auto& line : renderer.wrappedText(UI_10_FONT_ID, note.c_str(), width - 2 * SIDE, coverId.empty() ? 3 : 1)) {
      renderer.drawText(UI_10_FONT_ID, SIDE, y + 4, line.c_str());
      y += renderer.getLineHeight(UI_10_FONT_ID);
    }
    for (int i = 0; i < COUNT; i++) {
      const Control& c = CONTROLS[i];
      if (hidden(i)) continue;
      renderer.drawRoundedRect(c.x, c.y, c.w, c.h, i == selected ? 5 : 2, 12, true);
      if (c.label) {
        renderer.drawText(UI_12_FONT_ID, c.x + (c.w - renderer.getTextWidth(UI_12_FONT_ID, c.label)) / 2,
                          c.y + (c.h - renderer.getLineHeight(UI_12_FONT_ID)) / 2, c.label);
        continue;
      }
      drawIcon48(renderer, i == 1 && playing ? icons::Pause : c.icon, c.x + (c.w - ICON_PX) / 2, c.y + (c.h - ICON_PX) / 2);
    }
    // Volume between its two buttons.
    const int left = 140;
    const int barWidth = 200;
    const std::string label = volume < 0 ? (player.empty() ? "Volume" : "Volume is set there") : "Volume " + std::to_string(volume);
    renderer.drawText(UI_12_FONT_ID, left + (barWidth - renderer.getTextWidth(UI_12_FONT_ID, label.c_str())) / 2, 646,
                      label.c_str());
    if (volume >= 0) renderer.drawRect(left, 694, barWidth, 16, 2, true);
    if (volume > 0) renderer.fillRect(left, 694, barWidth * volume / 100, 16);
    const bool clean = ++paints >= 10;
    if (clean) paints = 0;
    renderer.displayBuffer(clean ? HalDisplay::HALF_REFRESH : HalDisplay::FAST_REFRESH);
  }

 private:
  // A phone or tablet that keeps its own volume has no volume buttons here.
  bool hidden(const int i) const { return (i == 3 || i == 4) && volume < 0 && !player.empty(); }

  void drawCover(const int left, const int top) const {
    if (cover.size() != COVER_BYTES) {
      renderer.drawRect(left, top, COVER, COVER, true);
      return;
    }
    for (int y = 0; y < COVER; y++) {
      for (int x = 0; x < COVER; x++) {
        if (static_cast<uint8_t>(cover[(y * COVER + x) / 8]) & (0x80 >> (x % 8))) renderer.drawPixel(left + x, top + y);
      }
    }
  }

  void select(const int index) {
    {
      RenderLock lock(*this);
      selected = index;
    }
    requestUpdate();
  }

  void askCover() {
    Bridge::get().cancel(coverTicket);
    coverTicket = coverId.empty() ? 0 : Bridge::get().send("GET", std::string(PATH) + "/cover/" + coverId);
  }

  void ask() {
    lastAsk = millis();
    ticket = Bridge::get().send("GET", PATH);
  }

  void act(const int index) {
    lastInput = millis();
    if (index >= PLAYLISTS) {
      Screen next;
      if (index == PLAYLISTS) {
        next = std::make_unique<Playlists>(renderer, mappedInput);
      } else if (index == QUEUE) {
        next = std::make_unique<QueueList>(renderer, mappedInput);
      } else {
        next = std::make_unique<DeviceList>(renderer, mappedInput);
      }
      startActivityForResult(std::move(next), [this](const ActivityResult&) {
        lastInput = millis();
        if (!ticket) ask();
      });
      return;
    }
    if (acting || hidden(index)) return;  // one press at a time: the screen would not show which press did what
    acting = true;
    wasPlaying = playing;
    wasVolume = volume;
    Bridge::get().cancel(ticket);
    JsonDocument body;
    body["op_id"] = Bridge::newOpId();
    body["action"] = CONTROLS[index].action;
    std::string json;
    serializeJson(body, json);
    lastAsk = millis();
    ticket = Bridge::get().send("POST", PATH, json);
    // Shown at once. The Mac's answer corrects it if it went another way.
    if (player.empty() || (index != 1 && (index < 3 || volume < 0))) return;
    {
      RenderLock lock(*this);
      if (index == 1) {
        playing = !playing;
      } else {
        volume = std::clamp(volume + (index == 4 ? 10 : -10), 0, 100);
      }
    }
    requestUpdate();
  }

  void show(const Reply& reply) {
    JsonDocument doc;
    std::string nextTitle = title, nextArtist = artist, nextPlayer = player, nextNote = reply.error, nextCover = coverId, nextDevice = device;
    bool nextPlaying = playing;
    int nextVolume = volume;
    if (reply.ok() && deserializeJson(doc, reply.body)) {
      nextNote = "The Mac sent an answer this reader cannot read.";
    } else if (reply.ok()) {
      nextCover = doc["cover"] | "";
      nextTitle = doc["title"] | "";
      nextArtist = doc["artist"] | "";
      nextPlayer = doc["app"] | "";
      nextDevice = doc["other"] | false ? doc["device"] | "" : "";
      nextPlaying = doc["playing"] | false;
      nextVolume = doc["volume"] | -1;
      nextNote = doc["error"] | "";
      if (nextTitle.empty()) nextTitle = nextPlayer.empty() ? "Spotify is closed" : "Nothing is playing";
    }
    if (nextTitle == title && nextArtist == artist && nextPlayer == player && nextNote == note && nextPlaying == playing &&
        nextVolume == volume && nextCover == coverId && nextDevice == device) {
      return;  // nothing to repaint
    }
    const bool newCover = nextCover != coverId;
    {
      RenderLock lock(*this);
      title = nextTitle;
      artist = nextArtist;
      player = nextPlayer;
      device = nextDevice;
      note = nextNote;
      playing = nextPlaying;
      volume = nextVolume;
      if (newCover) {
        coverId = nextCover;
        cover.clear();
      }
    }
    if (newCover) askCover();
    requestUpdate();
  }
};
}  // namespace

Screen musicApp(GfxRenderer& renderer, MappedInputManager& mappedInput) {
  return std::make_unique<MusicScreen>(renderer, mappedInput);
}
}  // namespace pocketos
#endif
