#ifndef POCKETOS_WITHOUT_BRIEFING
#include "Apps.h"
#include "pocketos/ui/PagedText.h"
#include "pocketos/ui/PocketList.h"

namespace pocketos {
namespace {
constexpr const char* PATH = "/v1/briefing";

class BriefingScreen final : public PagedText {
  uint32_t ticket = 0;

 public:
  BriefingScreen(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : PagedText("PocketBriefing", "Daily briefing", renderer, mappedInput) {}

  void onEnter() override {
    PagedText::onEnter();
    setActions({"Update"});
    std::string body;
    time_t when = 0;
    if (Bridge::cached(PATH, body, when)) show(body);
    ask(!hasContent() ? "Loading from the Mac" : isOld(when) ? savedCopy(when) + ", updating" : "");
  }

  void onExit() override {
    Bridge::get().cancel(ticket);
    PagedText::onExit();
  }

 protected:
  void onAction(int) override { ask("Updating"); }

  void tick() override {
    Reply reply;
    if (!Bridge::get().poll(ticket, reply)) return;
    ticket = 0;
    if (reply.ok()) show(reply.body);
    setNote(reply.error);
  }

 private:
  void ask(std::string why) {
    Bridge::get().cancel(ticket);
    ticket = Bridge::get().send("GET", PATH, {}, Bridge::Keep::Answer);
    setNote(std::move(why));
  }

  // Sections are separated by an empty line, and each starts with its name in capitals.
  void show(const std::string& body) {
    JsonDocument doc;
    if (deserializeJson(doc, body)) return;
    const std::string text = doc["text"] | "";
    std::vector<Block> next;
    next.push_back({doc["title"] | "", ""});
    size_t at = 0;
    while (at < text.size()) {
      const size_t end = std::min(text.find("\n\n", at), text.size());
      const std::string part = text.substr(at, end - at);
      at = end + 2;
      const size_t eol = std::min(part.find('\n'), part.size());
      std::string heading = part.substr(0, eol);
      if (std::any_of(heading.begin(), heading.end(), [](const char c) { return c >= 'a' && c <= 'z'; })) {
        next.push_back({"", part});
        continue;
      }
      for (size_t i = 1; i < heading.size(); i++) heading[i] = static_cast<char>(tolower(heading[i]));
      next.push_back({heading, eol < part.size() ? part.substr(eol + 1) : ""});
    }
    setContent(std::move(next));
  }
};
}  // namespace

Screen briefingApp(GfxRenderer& renderer, MappedInputManager& mappedInput) {
  return std::make_unique<BriefingScreen>(renderer, mappedInput);
}
}  // namespace pocketos
#endif
