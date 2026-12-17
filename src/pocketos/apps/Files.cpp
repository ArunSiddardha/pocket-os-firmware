#ifndef POCKETOS_WITHOUT_FILES
#include <HalStorage.h>

#include <algorithm>

#include "Apps.h"
#include "pocketos/ui/PocketList.h"
#include "util/BookCacheUtils.h"

namespace pocketos {
namespace {
constexpr const char* PATH = "/v1/files";
constexpr const char* FOLDER = "/Books/From Mac";  // apart from the user's own books, so a copy never replaces one

// Files dropped into the Pocket Files folder on the Mac. One tap copies a file to the SD card, the next opens it.
class FileList final : public PocketList {
  struct File {
    std::string id, name, label;
    uint32_t size = 0;
    bool here = false;
    std::string target() const { return std::string(FOLDER) + "/" + name; }
  };
  std::vector<File> files;
  std::vector<int> fileOfRow;  // -1: the "Get all" row
  std::vector<size_t> waiting;
  int active = -1;
  int shownPercent = 0;
  unsigned long shownAt = 0;
  uint32_t copy = 0;

 public:
  FileList(GfxRenderer& renderer, MappedInputManager& mappedInput) : PocketList("PocketFiles", "Files", renderer, mappedInput) {}

  void onEnter() override {
    PocketList::onEnter();
    fetch(PATH);
  }
  void onExit() override {
    Bridge::get().cancel(copy);
    PocketList::onExit();
  }
  bool preventAutoSleep() override { return copy != 0 || PocketList::preventAutoSleep(); }

 protected:
  void onData(JsonDocument& doc) override {
    if (copy) return;  // the rows must not move under a running copy
    files.clear();
    for (JsonVariantConst item : doc["items"].as<JsonArrayConst>()) {
      File f{item["id"] | "", item["name"] | "", item["label"] | "", item["size"] | 0u};
      if (f.id.empty() || f.name.empty() || f.name.find('/') != f.name.npos) continue;
      f.here = onCard(f);
      files.push_back(std::move(f));
    }
    showRows();
    if (files.empty()) setNote("Put books or documents in the Pocket Files folder on your Mac. They appear here.");
  }

  void tick() override {
    Reply reply;
    if (Bridge::get().poll(copy, reply)) {
      copy = 0;
      File& f = files[active];
      active = -1;
      if (reply.ok() && !f.size) f.size = Bridge::get().received();  // it was still being prepared when listed
      f.here = reply.ok() && onCard(f);
      if (f.here) {
        RenderLock lock;
        clearBookCache(f.target());  // pages saved for an older version do not match this one
      }
      if (!f.here) {
        waiting.clear();
        setNote(reply.error.empty() ? "The file did not arrive whole. Try again." : reply.error);
      } else if (waiting.empty()) {
        setNote("Copied. Tap a file to open it.");
      }
      showRows();
      startNext();
      return;
    }
    if (active < 0 || !files[active].size || millis() - shownAt < 2000) return;
    const int percent = static_cast<int>(100ull * Bridge::get().received() / files[active].size);
    if (percent < shownPercent + 5) return;
    shownPercent = percent;
    shownAt = millis();
    showRows();
  }

  void activateIndex(const int index) override {
    app.clearTapFlash();
    const int at = fileOfRow[index];
    if (at < 0) {
      for (size_t i = 0; i < files.size(); i++) want(i);
    } else if (files[at].here) {
      const std::string path = files[at].target();
      Bridge::get().release();  // the reader's own screens use Wi-Fi themselves
      activityManager.goToReader(path);
      return;
    } else {
      want(at);
    }
    startNext();
    showRows();
  }

 private:
  static bool onCard(const File& f) {
    RenderLock lock;
    if (!Storage.exists(f.target().c_str())) return false;
    if (!f.size) return false;  // the Mac was still preparing it
    HalFile file = Storage.open(f.target().c_str());
    return file && file.fileSize() == f.size;
  }

  void want(const size_t i) {
    if (files[i].here || static_cast<int>(i) == active) return;
    if (std::find(waiting.begin(), waiting.end(), i) == waiting.end()) waiting.push_back(i);
  }

  void startNext() {
    if (copy || waiting.empty()) return;
    active = static_cast<int>(waiting.front());
    waiting.erase(waiting.begin());
    shownPercent = 0;
    shownAt = millis();
    copy = Bridge::get().download(std::string(PATH) + "/" + files[active].id, files[active].target());
    setNote("Copying " + files[active].name);
    showRows();
  }

  void showRows() {
    std::vector<Row> next;
    fileOfRow.clear();
    size_t missing = 0;
    for (const File& f : files) missing += !f.here;
    if (missing > 1 && !copy) {
      next.push_back({.label = "Get all " + std::to_string(missing) + " new files"});
      fileOfRow.push_back(-1);
    }
    for (const bool here : {false, true}) {
      bool first = true;
      for (size_t i = 0; i < files.size(); i++) {
        const File& f = files[i];
        if (f.here != here) continue;
        std::string value = here ? "Open" : f.label;
        if (static_cast<int>(i) == active) {
          value = f.size ? std::to_string(shownPercent) + "%" : "Copying";
        } else if (std::find(waiting.begin(), waiting.end(), i) != waiting.end()) {
          value = "Next";
        }
        next.push_back({.label = f.name, .value = value, .section = first ? (here ? "On this reader" : "On the Mac") : nullptr});
        fileOfRow.push_back(static_cast<int>(i));
        first = false;
      }
    }
    setRows(std::move(next));
  }
};
}  // namespace

Screen filesApp(GfxRenderer& renderer, MappedInputManager& mappedInput) {
  return std::make_unique<FileList>(renderer, mappedInput);
}
}  // namespace pocketos
#endif
