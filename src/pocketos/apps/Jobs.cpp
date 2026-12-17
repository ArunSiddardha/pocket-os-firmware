#ifndef POCKETOS_WITHOUT_JOBS
#include "Apps.h"
#include "pocketos/ui/PocketList.h"

namespace pocketos {
namespace {

// View only: nothing on this screen changes a job.
class JobList final : public PocketList {
 public:
  JobList(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : PocketList("PocketJobs", "Mac jobs", renderer, mappedInput) {}

  void onEnter() override {
    PocketList::onEnter();
    fetch("/v1/queue");
  }

 protected:
  void onData(JsonDocument& doc) override {
    std::vector<Row> next;
    std::string last;
    for (JsonVariantConst item : doc["items"].as<JsonArrayConst>()) {
      const std::string state = item["state"] | "";
      next.push_back({.label = item["name"] | "",
                      .subtitle = item["info"] | "",
                      .value = item["prio"] | "",
                      .section = state == last ? nullptr : heading(state)});
      last = state;
    }
    if (next.empty()) setNote("No jobs on the Mac.");
    setRows(std::move(next));
  }

  void activateIndex(int) override {
    app.clearTapFlash();
    fetch("/v1/queue");
  }

 private:
  static const char* heading(const std::string& state) {
    if (state == "running") return "Running";
    if (state == "queued") return "In the queue";
    if (state == "paused") return "Paused";
    return "Failed or blocked";
  }
};
}  // namespace

Screen jobsApp(GfxRenderer& renderer, MappedInputManager& mappedInput) {
  return std::make_unique<JobList>(renderer, mappedInput);
}
}  // namespace pocketos
#endif
