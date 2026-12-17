#ifndef POCKETOS_WITHOUT_TASKS
#include "Apps.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "pocketos/ui/PocketList.h"

namespace pocketos {
namespace {
constexpr const char* PATH = "/v1/tasks";

class TaskScreen final : public PocketList {
  JsonDocument tasks;  // what the list shows, including changes the Mac has not seen yet
  std::vector<int> taskOfRow;
  std::vector<uint32_t> changes;

 public:
  TaskScreen(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : PocketList("PocketTasks", "Tasks", renderer, mappedInput) {}

  void onEnter() override {
    PocketList::onEnter();
    showRows();
    fetch(PATH);
  }

  bool preventAutoSleep() override { return !changes.empty() || PocketList::preventAutoSleep(); }

 protected:
  void onData(JsonDocument& doc) override {
    // An answer read before a change was made would undo that change on screen.
    if (!changes.empty()) return;
    tasks.set(doc);
    showRows();
  }

  void tick() override {
    for (size_t i = 0; i < changes.size(); i++) {
      Reply reply;
      if (!Bridge::get().poll(changes[i], reply)) continue;
      changes.erase(changes.begin() + i);
      if (reply.kept) {
        setNote("Saved here. The Mac gets it at the next connection.");
      } else if (!reply.ok()) {
        setNote(reply.error);
      }
      if (changes.empty() && reply.status) fetch(PATH);
      return;
    }
  }

  void activateIndex(const int index) override {
    app.clearTapFlash();
    if (index == 0) {
      startActivityForResult(
          std::make_unique<KeyboardEntryActivity>(renderer, mappedInput, "Task, then a day if it has one", "", 200),
          [this](const ActivityResult& result) {
            const auto* typed = std::get_if<KeyboardResult>(&result.data);
            if (!result.isCancelled && typed && typed->text.find_first_not_of(' ') != std::string::npos) add(typed->text);
          });
      return;
    }
    JsonVariant task = tasks["items"][taskOfRow[index]];
    const std::string id = task["id"] | "";
    if (id.empty()) {
      setNote("This task is not on the Mac yet, so it cannot be ticked.");
      return;
    }
    const bool done = !(task["done"] | false);
    task["done"] = done;
    JsonDocument body;
    body["op_id"] = Bridge::newOpId();
    body["done"] = done;
    submit("PATCH", std::string(PATH) + "/" + id, body);
  }

 private:
  void add(const std::string& title) {
    if (!tasks["items"].is<JsonArray>()) tasks["items"].to<JsonArray>();
    JsonObject task = tasks["items"].add<JsonObject>();
    task["title"] = title;
    task["done"] = false;
    JsonDocument body;
    body["op_id"] = Bridge::newOpId();
    body["title"] = title;
    body["parse"] = true;  // the Mac reads "tomorrow" or "friday" at the end as the due day
    submit("POST", PATH, body);
  }

  void submit(const char* method, const std::string& path, const JsonDocument& body) {
    std::string text;
    serializeJson(body, text);
    changes.push_back(Bridge::get().send(method, path, text, Bridge::Keep::Change));
    std::string copy;
    serializeJson(tasks, copy);
    Bridge::store(PATH, copy, time(nullptr));
    showRows();
  }

  void showRows() {
    std::vector<Row> next;
    taskOfRow.assign(1, -1);
    next.push_back({.label = "Add a task"});
    for (const bool done : {false, true}) {
      bool first = true;
      int i = 0;
      for (JsonVariantConst item : tasks["items"].as<JsonArrayConst>()) {
        const int at = i++;
        if ((item["done"] | false) != done) continue;
        next.push_back({.label = item["title"] | "",
                        .subtitle = item["label"] | "",
                        .section = first ? (done ? "Done" : "To do") : nullptr,
                        .toggle = true,
                        .checked = done});
        taskOfRow.push_back(at);
        first = false;
      }
    }
    setRows(std::move(next));
  }
};
}  // namespace

Screen tasksApp(GfxRenderer& renderer, MappedInputManager& mappedInput) {
  return std::make_unique<TaskScreen>(renderer, mappedInput);
}
}  // namespace pocketos
#endif
