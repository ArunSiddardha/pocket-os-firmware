#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

#include <string>
#include <vector>

#include "activities/Activity.h"
#include "pocketos/net/Bridge.h"
#include "util/ButtonNavigator.h"

namespace pocketos {

// Text in whole pages with up to three buttons below it. Tap the left third to go back a page and the rest to go on.
class PagedText : public Activity {
 public:
  struct Block {
    std::string heading;
    std::string text;
    bool operator==(const Block&) const = default;
  };

  PagedText(const char* name, std::string title, GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity(name, renderer, mappedInput), title(std::move(title)) {}

  void onEnter() override;
  void loop() override;
  void render(RenderLock&&) override;

 protected:
  // `startAt` is the block whose first line should be on the page shown.
  void setContent(std::vector<Block>&& next, size_t startAt = 0);
  void setNote(std::string text);
  void setActions(std::vector<std::string>&& labels);
  virtual void onAction(int index) {}
  virtual void tick() {}

  std::string title;
  std::string note;  // up to two lines under the text
  bool hasContent() const { return !blocks.empty(); }
  // The user has turned to an earlier page, so new text must not move it.
  bool readingBack() const { return moved && page + 1 < pages.size(); }
  unsigned long sinceTouch() const { return millis() - touchedAt; }

 private:
  struct Line {
    std::string text;
    int gap;  // space above, dropped at the top of a page
    bool heading;
  };
  struct Box {
    int x, y, w, h;
  };
  void layout(int width, int height);
  void turn(int by);
  int footerTop() const;
  std::vector<Box> buttonBoxes() const;

  std::vector<Block> blocks;
  std::vector<Line> lines;
  std::vector<size_t> pages;  // first line of each page
  std::vector<std::string> actions;
  ButtonNavigator buttonNavigator;
  size_t startBlock = 0;
  size_t page = 0;
  int turns = 0;
  bool moved = false;  // pages were turned since the text was set
  unsigned long touchedAt = 0;
  bool dirty = true;
};

// Follows a job on the Mac until it ends. Call poll() from tick().
class JobWatch {
 public:
  ~JobWatch() { stop(); }
  void start(std::string jobId);
  void stop();
  bool active() const { return !id.empty(); }
  // True once, when the job has ended. `ok` is false for a failure, and `text` then says why.
  bool poll(bool& ok, std::string& text);

 private:
  std::string id;
  uint32_t ticket = 0;
  unsigned long startedAt = 0;
  unsigned long nextAt = 0;
};

}  // namespace pocketos
