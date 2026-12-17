#pragma once
#include <ArduinoJson.h>

#include <string>
#include <vector>

#include "activities/UiListActivity.h"
#include "pocketos/net/Bridge.h"

namespace pocketos {

// "Saved copy from 5 min ago"
std::string savedCopy(time_t when);
// Whether a saved copy is old enough to say so. A newer one is shown as it is while the fresh one loads.
bool isOld(time_t when);

// A list screen fed by one GET from the Mac. Shows the saved copy at once, then the fresh answer.
class PocketList : public UiListActivity {
 public:
  void onExit() override;
  bool preventAutoSleep() override { return ticket != 0; }

 protected:
  struct Row {
    std::string label;
    std::string subtitle = {};
    std::string value = {};
    const char* section = nullptr;  // heading above this row
    bool toggle = false;
    bool checked = false;
    bool enabled = true;
    bool operator==(const Row&) const = default;
  };

  PocketList(const char* name, const char* title, GfxRenderer& renderer, MappedInputManager& mappedInput)
      : UiListActivity(name, renderer, mappedInput), title(title) {}

  // Asks for `path`. With `keep`, the last answer is shown while waiting.
  void fetch(const std::string& path, bool keep = true);
  virtual void onData(JsonDocument& doc) {}
  virtual void tick() {}

  void setRows(std::vector<Row>&& next);
  void setNote(std::string text);

  void navigateButtons() override;
  int listCount() const override { return static_cast<int>(rows.size()); }
  void buildScreen(UiScreen& screen) override;
  bool handleCustomInput() override;
  const char* headerTitle() const override { return title; }

  // Whether the data onData() is handling came from the SD card.
  bool fromCache() const { return cachedData; }

  std::vector<Row> rows;
  std::string note;  // one line above the list

 private:
  const char* title;
  std::vector<freeink::ui::ListItem> items;
  std::vector<std::string> noteLines;
  bool buttonsUsed = false;  // the selection is drawn only once a button moves it
  uint32_t ticket = 0;
  bool haveData = false;
  bool cachedData = true;
};

}  // namespace pocketos
