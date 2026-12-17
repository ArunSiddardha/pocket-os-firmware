#include "PagedText.h"

#include <HalDisplay.h>

#include <algorithm>

#include "components/UITheme.h"
#include "fontIds.h"

namespace pocketos {
namespace {
constexpr int SIDE = 24;
constexpr int BUTTON_HEIGHT = 72;
constexpr int BUTTON_GAP = 12;
constexpr int BODY_FONT = NOTOSANS_14_FONT_ID;
constexpr int SMALL_FONT = UI_10_FONT_ID;
constexpr int NOTE_LINES = 2;
constexpr int CLEAN_EVERY = 12;  // pages between refreshes that clear ghosting
}  // namespace

void PagedText::onEnter() {
  Activity::onEnter();
  touchedAt = millis();
  requestUpdate();
}

void PagedText::setContent(std::vector<Block>&& next, const size_t startAt) {
  if (next == blocks && startAt == startBlock) return;
  {
    RenderLock lock(*this);
    blocks = std::move(next);
    startBlock = startAt;
    moved = false;
    dirty = true;
  }
  requestUpdate();
}

void PagedText::setNote(std::string text) {
  if (text == note) return;
  {
    RenderLock lock(*this);
    note = std::move(text);
  }
  requestUpdate();
}

void PagedText::setActions(std::vector<std::string>&& labels) {
  if (labels == actions) return;
  {
    RenderLock lock(*this);
    if (labels.empty() != actions.empty()) dirty = true;
    actions = std::move(labels);
  }
  requestUpdate();
}

int PagedText::footerTop() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  int y = renderer.getScreenHeight() - metrics.buttonHintsHeight - 12;
  if (!actions.empty()) y -= BUTTON_HEIGHT + 12;
  return y - NOTE_LINES * renderer.getLineHeight(SMALL_FONT);
}

std::vector<PagedText::Box> PagedText::buttonBoxes() const {
  std::vector<Box> boxes;
  const int count = static_cast<int>(actions.size());
  if (!count) return boxes;
  const int width = (renderer.getScreenWidth() - 2 * SIDE - BUTTON_GAP * (count - 1)) / count;
  const int y = footerTop() + NOTE_LINES * renderer.getLineHeight(SMALL_FONT) + 12;
  for (int i = 0; i < count; i++) boxes.push_back({SIDE + i * (width + BUTTON_GAP), y, width, BUTTON_HEIGHT});
  return boxes;
}

void PagedText::layout(const int width, const int height) {
  lines.clear();
  pages.assign(1, 0);
  page = 0;
  const int lineHeight = renderer.getLineHeight(BODY_FONT);
  size_t startLine = 0;
  for (size_t b = 0; b < blocks.size(); b++) {
    if (b == startBlock) startLine = lines.size();
    const Block& block = blocks[b];
    int gap = lineHeight;
    if (!block.heading.empty()) {
      for (auto& text : renderer.wrappedText(BODY_FONT, block.heading.c_str(), width, 3, EpdFontFamily::BOLD)) {
        lines.push_back({std::move(text), gap, true});
        gap = 0;
      }
    }
    size_t at = 0;
    while (at <= block.text.size()) {
      const size_t eol = std::min(block.text.find('\n', at), block.text.size());
      const std::string paragraph = block.text.substr(at, eol - at);
      at = eol + 1;
      if (paragraph.find_first_not_of(" \r\t") == paragraph.npos) {
        gap = std::max(gap, lineHeight / 2);
        continue;
      }
      for (auto& text : renderer.wrappedText(BODY_FONT, paragraph.c_str(), width, 2000)) {
        lines.push_back({std::move(text), gap, false});
        gap = 0;
      }
    }
  }
  int y = 0;
  for (size_t i = 0; i < lines.size(); i++) {
    const bool first = i == pages.back();
    int need = (first ? 0 : lines[i].gap) + lineHeight;
    // A heading stays with the line after it.
    const bool keepNext = lines[i].heading && i + 1 < lines.size();
    if (!first && y + need + (keepNext ? lineHeight : 0) > height) {
      pages.push_back(i);
      y = 0;
      need = lineHeight;
    }
    y += need;
    if (i == startLine) page = pages.size() - 1;
  }
}

void PagedText::turn(const int by) {
  touchedAt = millis();
  {
    RenderLock lock(*this);
    const int next = static_cast<int>(page) + by;
    if (next < 0 || next >= static_cast<int>(pages.size())) return;
    page = static_cast<size_t>(next);
    turns++;
    moved = true;
  }
  requestUpdate();
}

void PagedText::loop() {
  tick();
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    finish();
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm) && !actions.empty()) {
    touchedAt = millis();
    onAction(0);
    return;
  }
  int x = 0;
  int y = 0;
  if (mappedInput.wasScreenTapped(x, y)) {
    const auto boxes = buttonBoxes();
    for (size_t i = 0; i < boxes.size(); i++) {
      const Box& b = boxes[i];
      if (x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h) {
        touchedAt = millis();
        onAction(static_cast<int>(i));
        return;
      }
    }
    const auto& metrics = UITheme::getInstance().getMetrics();
    if (y > metrics.topPadding + metrics.headerHeight && y < footerTop()) {
      turn(x < renderer.getScreenWidth() / 3 ? -1 : 1);
    }
    return;
  }
  switch (mappedInput.wasSwipe()) {
    case MappedInputManager::SwipeDir::Left:
    case MappedInputManager::SwipeDir::Up:
      turn(1);
      return;
    case MappedInputManager::SwipeDir::Right:
    case MappedInputManager::SwipeDir::Down:
      turn(-1);
      return;
    default:
      break;
  }
  buttonNavigator.onNextPress([this] { turn(1); });
  buttonNavigator.onPreviousPress([this] { turn(-1); });
}

void PagedText::render(RenderLock&&) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int width = renderer.getScreenWidth();
  const int top = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing;
  const int bottom = footerTop();
  if (dirty) {
    layout(width - 2 * SIDE, bottom - 12 - top);
    dirty = false;
  }
  renderer.clearScreen();
  const std::string shown = renderer.truncatedText(UI_12_FONT_ID, title.c_str(), width - 90);
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, width, metrics.headerHeight}, shown.c_str());

  const int lineHeight = renderer.getLineHeight(BODY_FONT);
  const size_t first = pages.empty() ? 0 : pages[page];
  const size_t last = page + 1 < pages.size() ? pages[page + 1] : lines.size();
  int y = top;
  for (size_t i = first; i < last; i++) {
    if (i != first) y += lines[i].gap;
    renderer.drawText(BODY_FONT, SIDE, y, lines[i].text.c_str(), true,
                      lines[i].heading ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR);
    y += lineHeight;
  }

  int noteWidth = width - 2 * SIDE;
  if (pages.size() > 1) {
    const std::string where = std::to_string(page + 1) + " of " + std::to_string(pages.size());
    const int w = renderer.getTextWidth(SMALL_FONT, where.c_str());
    renderer.drawText(SMALL_FONT, width - SIDE - w, bottom, where.c_str());
    noteWidth -= w + 16;
  }
  if (!note.empty()) {
    int at = bottom;
    for (const auto& line : renderer.wrappedText(SMALL_FONT, note.c_str(), noteWidth, NOTE_LINES)) {
      renderer.drawText(SMALL_FONT, SIDE, at, line.c_str());
      at += renderer.getLineHeight(SMALL_FONT);
    }
  }
  const auto boxes = buttonBoxes();
  for (size_t i = 0; i < boxes.size(); i++) {
    const Box& b = boxes[i];
    renderer.drawRect(b.x, b.y, b.w, b.h, 2, true);
    const std::string label = renderer.truncatedText(UI_12_FONT_ID, actions[i].c_str(), b.w - 16);
    renderer.drawText(UI_12_FONT_ID, b.x + (b.w - renderer.getTextWidth(UI_12_FONT_ID, label.c_str())) / 2,
                      b.y + (b.h - renderer.getLineHeight(UI_12_FONT_ID)) / 2, label.c_str());
  }
  const bool clean = turns >= CLEAN_EVERY;
  if (clean) turns = 0;
  renderer.displayBuffer(clean ? HalDisplay::HALF_REFRESH : HalDisplay::FAST_REFRESH);
}

void JobWatch::start(std::string jobId) {
  stop();
  id = std::move(jobId);
  startedAt = millis();
  nextAt = startedAt + 3000;
}

void JobWatch::stop() {
  Bridge::get().cancel(ticket);
  ticket = 0;
  id.clear();
}

bool JobWatch::poll(bool& ok, std::string& text) {
  if (!active()) return false;
  if (!ticket) {
    if (static_cast<long>(millis() - nextAt) >= 0) ticket = Bridge::get().send("GET", "/v1/jobs/" + id);
    return false;
  }
  Reply reply;
  if (!Bridge::get().poll(ticket, reply)) return false;
  ticket = 0;
  const unsigned long waited = millis() - startedAt;
  nextAt = millis() + (waited < 60000 ? 4000 : 15000);
  JsonDocument doc;
  const bool read = reply.ok() && !deserializeJson(doc, reply.body);
  const std::string state = read ? doc["state"] | "" : "";
  if (state == "done" || state == "failed") {
    ok = state == "done";
    text = doc["text"] | "";
    if (!ok && text.empty()) text = "The Mac could not finish this.";
  } else if (reply.status == 404 || reply.status == 401) {
    ok = false;
    text = reply.error;
  } else if (waited > 10ul * 60 * 1000) {
    ok = false;
    text = "Still working on the Mac. Open this again later.";
  } else {
    return false;  // still working, or the Mac was briefly out of reach
  }
  id.clear();
  return true;
}

}  // namespace pocketos
