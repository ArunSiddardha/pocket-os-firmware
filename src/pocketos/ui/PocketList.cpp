#include "PocketList.h"

#include <algorithm>
#include <ctime>

#include "components/UITheme.h"
#include "fontIds.h"

namespace fui = freeink::ui;

namespace pocketos {

std::string savedCopy(const time_t when) {
  const long minutes = static_cast<long>((time(nullptr) - when) / 60);
  if (minutes < 1) return "Saved copy from just now";
  if (minutes < 60) return "Saved copy from " + std::to_string(minutes) + " min ago";
  if (minutes < 48 * 60) return "Saved copy from " + std::to_string(minutes / 60) + " h ago";
  return "Saved copy from " + std::to_string(minutes / 1440) + " days ago";
}

bool isOld(const time_t when) { return time(nullptr) - when > 5 * 60; }

void PocketList::onExit() {
  Bridge::get().cancel(ticket);
  ticket = 0;
  UiListActivity::onExit();
}

void PocketList::fetch(const std::string& path, const bool keep) {
  std::string body;
  time_t when = 0;
  JsonDocument doc;
  if (keep && !haveData && Bridge::cached(path, body, when) && !deserializeJson(doc, body)) {
    haveData = true;
    cachedData = true;
    onData(doc);
    setNote(isOld(when) ? savedCopy(when) + ", updating" : "");
  } else {
    setNote(haveData ? "" : "Loading from the Mac");
  }
  Bridge::get().cancel(ticket);
  ticket = Bridge::get().send("GET", path, {}, keep ? Bridge::Keep::Answer : Bridge::Keep::Nothing);
}

bool PocketList::handleCustomInput() {
  Reply reply;
  if (Bridge::get().poll(ticket, reply)) {
    ticket = 0;
    JsonDocument doc;
    if (!reply.ok()) {
      setNote(reply.error);
    } else if (deserializeJson(doc, reply.body)) {
      setNote("The Mac sent an answer this reader cannot read.");
    } else {
      haveData = true;
      cachedData = false;
      setNote("");
      onData(doc);
    }
  }
  tick();
  return false;
}

void PocketList::navigateButtons() {
  const auto used = [this] {
    if (buttonsUsed) return false;
    buttonsUsed = true;
    requestUpdate();
    return true;
  };
  bool first = false;
  ButtonNavigator::onNextPress([&] { first = used(); });
  ButtonNavigator::onPreviousPress([&] { first = used(); });
  if (!first) UiListActivity::navigateButtons();
}

void PocketList::setRows(std::vector<Row>&& next) {
  if (next == rows) return;  // nothing new, so the screen need not be painted again
  {
    RenderLock lock(*this);
    rows = std::move(next);
    closeRouting();  // until these rows are on screen, a tap would pick one by the old positions
    if (nav.selected >= static_cast<int>(rows.size())) nav.requestSelection(0);
  }
  requestUpdate();
}

void PocketList::setNote(std::string text) {
  if (text == note) return;
  {
    RenderLock lock(*this);
    note = std::move(text);
  }
  requestUpdate();
}

void PocketList::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  screen.setContentMarginFromScreen(fui::Insets{static_cast<int16_t>(metrics.topPadding + metrics.headerHeight), 0,
                                                static_cast<int16_t>(std::max(metrics.buttonHintsHeight, 28)), 0});  // clear of the Home key
  screen.spacer(static_cast<int16_t>(metrics.verticalSpacing));
  if (!note.empty()) {
    const int pad = metrics.listInset + metrics.listSidePadding;
    const int lineHeight = renderer.getLineHeight(UI_10_FONT_ID);
    noteLines = renderer.wrappedText(UI_10_FONT_ID, note.c_str(), renderer.getScreenWidth() - 2 * pad, 4);
    for (const auto& line : noteLines) {
      const auto at = screen.takeTop(static_cast<int16_t>(lineHeight));
      renderer.drawText(UI_10_FONT_ID, pad, at.y, line.c_str());
    }
    screen.spacer(static_cast<int16_t>(metrics.verticalSpacing));
  }
  if (rows.empty()) return;

  items.assign(rows.size(), {});
  for (size_t i = 0; i < rows.size(); i++) {
    const Row& row = rows[i];
    auto& item = items[i];
    item.label = row.label.c_str();
    item.subtitle = row.subtitle.empty() ? nullptr : row.subtitle.c_str();
    item.value = row.value.empty() ? nullptr : row.value.c_str();
    item.sectionHeading = row.section;
    item.toggle = row.toggle;
    item.toggleChecked = row.checked;
    item.enabled = row.enabled;
    item.actionValue = static_cast<int16_t>(i);
  }
  fui::ListProps props;
  props.items = items.data();
  props.count = static_cast<uint16_t>(items.size());
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch;
  props.valueInset = 8;
  props.rowHeight = 72;
  props.labelText = screen.theme().bodyText;
  props.labelText.maxLines = 2;
  // An outline marks the selection. The theme's dotted grey makes text hard to read on this panel.
  props.rowStyles.explicitlySet = true;
  auto& chosen = props.rowStyles.selected;
  if (buttonsUsed) {
    chosen.border = fui::Paint::solid(fui::Color::Black);
    chosen.borderWidth = 2;
    chosen.radius = 6;
  }
  props.rowStyles.focused = props.rowStyles.active = chosen;
  syncListViewport(screen, props);
  screen.list(props);
}

}  // namespace pocketos
