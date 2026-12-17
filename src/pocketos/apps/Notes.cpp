#ifndef POCKETOS_WITHOUT_NOTES
#include "Apps.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "pocketos/ui/PagedText.h"
#include "pocketos/ui/PocketList.h"

namespace pocketos {
namespace {
constexpr const char* PATH = "/v1/notes";

std::string urlEncode(const std::string& text) {
  std::string out;
  char hex[4];
  for (const unsigned char c : text) {
    if (isalnum(c)) {
      out += static_cast<char>(c);
    } else {
      snprintf(hex, sizeof(hex), "%%%02X", c);
      out += hex;
    }
  }
  return out;
}

class NoteScreen final : public PagedText {
  const std::string path;
  std::string text;
  int rev = 0;
  uint32_t ticket = 0;
  uint32_t change = 0;

 public:
  NoteScreen(GfxRenderer& renderer, MappedInputManager& mappedInput, const std::string& id, std::string title)
      : PagedText("PocketNote", std::move(title), renderer, mappedInput), path(std::string(PATH) + "/" + id) {}

  void onEnter() override {
    PagedText::onEnter();
    std::string body;
    time_t when = 0;
    if (Bridge::cached(path, body, when)) show(body);
    ticket = Bridge::get().send("GET", path, {}, Bridge::Keep::Answer);
    setNote(!hasContent() ? "Loading from the Mac" : isOld(when) ? savedCopy(when) + ", updating" : "");
  }

  void onExit() override {
    Bridge::get().cancel(ticket);
    PagedText::onExit();
  }

 protected:
  void tick() override {
    Reply reply;
    if (Bridge::get().poll(ticket, reply)) {
      ticket = 0;
      if (reply.ok() && !change) show(reply.body);
      setNote(reply.error);
    }
    if (Bridge::get().poll(change, reply)) {
      change = 0;
      JsonDocument doc;
      if (reply.kept) {
        keepCopy();  // with the old revision: if the Mac's note changes too, both versions are kept
        setNote("Saved here. The Mac gets it at the next connection.");
        setActions({});  // the next edit needs the revision the Mac will give this one
      } else if (!reply.ok() || deserializeJson(doc, reply.body)) {
        setNote(reply.error);
      } else if (doc["conflict"] | false) {
        setNote("This note had changed on the Mac, so your version was saved as a new note.");
        setActions({});
      } else {
        rev = doc["rev"] | rev;
        keepCopy();
        setNote("Saved");
      }
    }
  }

  void onAction(int) override {
    if (change) return;
    startActivityForResult(std::make_unique<KeyboardEntryActivity>(renderer, mappedInput, "Add to this note", "", 1000),
                           [this](const ActivityResult& result) {
                             const auto* typed = std::get_if<KeyboardResult>(&result.data);
                             if (result.isCancelled || !typed || typed->text.empty()) return;
                             append(typed->text);
                           });
  }

 private:
  // The offline copy must show this edit too.
  void keepCopy() {
    JsonDocument doc;
    doc["text"] = text;
    doc["rev"] = rev;
    std::string json;
    serializeJson(doc, json);
    Bridge::store(path, json, time(nullptr));
  }

  void append(const std::string& more) {
    text += "\n" + more;
    JsonDocument body;
    body["op_id"] = Bridge::newOpId();
    body["rev"] = rev;
    body["body"] = text;
    std::string json;
    serializeJson(body, json);
    change = Bridge::get().send("PATCH", path, json, Bridge::Keep::Change);
    setContent({{"", text}}, 0);
    setNote("Saving");
  }

  void show(const std::string& body) {
    JsonDocument doc;
    if (deserializeJson(doc, body)) return;
    text = doc["text"] | "";
    rev = doc["rev"] | 0;
    setContent({{"", text}});
    setActions({"Add text"});
  }
};

class NoteList final : public PocketList {
  std::vector<std::string> ids;
  std::vector<std::string> titles;
  std::string search;
  uint32_t change = 0;

 public:
  NoteList(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : PocketList("PocketNotes", "Notes", renderer, mappedInput) {}

  void onEnter() override {
    PocketList::onEnter();
    JsonDocument none;
    onData(none);
    reload();
  }

 protected:
  void onData(JsonDocument& doc) override {
    std::vector<Row> next;
    ids.clear();
    titles.clear();
    next.push_back({.label = "New note"});
    next.push_back({.label = search.empty() ? "Search" : "Search: " + search});
    for (JsonVariantConst item : doc["items"].as<JsonArrayConst>()) {
      const std::string title = item["title"] | "";
      const std::string preview = item["preview"] | "";
      next.push_back({.label = title,
                      .subtitle = preview == title ? "" : preview,
                      .section = ids.empty() ? (search.empty() ? "Your notes" : "Found") : nullptr});
      ids.push_back(item["id"] | "");
      titles.push_back(title);
    }
    setRows(std::move(next));
  }

  void tick() override {
    Reply reply;
    if (!Bridge::get().poll(change, reply)) return;
    change = 0;
    if (reply.kept) {
      setNote("Saved here. The Mac gets it at the next connection.");
    } else if (!reply.ok()) {
      setNote(reply.error);
    } else {
      reload();
    }
  }

  void activateIndex(const int index) override {
    app.clearTapFlash();
    if (index >= 2) {
      startActivityForResult(std::make_unique<NoteScreen>(renderer, mappedInput, ids[index - 2], titles[index - 2]),
                             [this](const ActivityResult&) { reload(); });
      return;
    }
    const bool isNew = index == 0;
    startActivityForResult(
        std::make_unique<KeyboardEntryActivity>(renderer, mappedInput, isNew ? "New note" : "Search notes",
                                                isNew ? "" : search, isNew ? 1000 : 60),
        [this, isNew](const ActivityResult& result) {
          const auto* typed = std::get_if<KeyboardResult>(&result.data);
          if (result.isCancelled || !typed) return;
          if (!isNew) {
            search = typed->text;
            reload();
          } else if (typed->text.find_first_not_of(' ') != std::string::npos) {
            JsonDocument body;
            body["op_id"] = Bridge::newOpId();
            body["body"] = typed->text;
            std::string json;
            serializeJson(body, json);
            change = Bridge::get().send("POST", PATH, json, Bridge::Keep::Change);
            setNote("Saving");
          }
        });
  }

 private:
  void reload() {
    if (search.empty()) {
      fetch(PATH);
    } else {
      fetch(std::string(PATH) + "?q=" + urlEncode(search), false);
    }
  }
};
}  // namespace

Screen notesApp(GfxRenderer& renderer, MappedInputManager& mappedInput) {
  return std::make_unique<NoteList>(renderer, mappedInput);
}
}  // namespace pocketos
#endif
