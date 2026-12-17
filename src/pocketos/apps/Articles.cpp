#ifndef POCKETOS_WITHOUT_ARTICLES
#include "Apps.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "pocketos/ui/PagedText.h"
#include "pocketos/ui/PocketList.h"

namespace pocketos {
namespace {
constexpr const char* PATH = "/v1/articles";

class ArticleScreen final : public PagedText {
  const std::string path;
  std::string text;
  std::string summary;
  bool showingSummary = false;
  uint32_t ticket = 0;
  uint32_t ask = 0;
  JobWatch job;

 public:
  ArticleScreen(GfxRenderer& renderer, MappedInputManager& mappedInput, const std::string& id, std::string title)
      : PagedText("PocketArticle", std::move(title), renderer, mappedInput), path(std::string(PATH) + "/" + id) {}

  void onEnter() override {
    PagedText::onEnter();
    std::string body;
    time_t when = 0;
    if (Bridge::cached(path, body, when)) {
      show(body);  // articles do not change, so a saved one needs no connection
    } else {
      ticket = Bridge::get().send("GET", path, {}, Bridge::Keep::Answer);
      setNote("Loading from the Mac");
    }
  }

  void onExit() override {
    Bridge::get().cancel(ticket);
    Bridge::get().cancel(ask);
    job.stop();
    PagedText::onExit();
  }

 protected:
  void tick() override {
    Reply reply;
    if (Bridge::get().poll(ticket, reply)) {
      ticket = 0;
      if (reply.ok()) show(reply.body);
      setNote(reply.error);
    }
    if (Bridge::get().poll(ask, reply)) {
      ask = 0;
      JsonDocument doc;
      if (reply.ok() && !deserializeJson(doc, reply.body)) {
        job.start(doc["job"] | "");
      } else {
        setNote(reply.error);
      }
    }
    bool ok = false;
    std::string result;
    if (job.poll(ok, result)) {
      setNote(ok ? "" : result);
      if (ok) {
        summary = result;
        keep();
        showSummary(true);
      }
    }
  }

  void onAction(int) override {
    if (showingSummary || !summary.empty()) {
      showSummary(!showingSummary);
    } else if (!ask && !job.active()) {
      ask = Bridge::get().send("POST", path + "/summary", "{}");
      setNote("The Mac is writing a summary. You can keep reading.");
    }
  }

 private:
  void show(const std::string& body) {
    JsonDocument doc;
    if (deserializeJson(doc, body)) return;
    text = doc["text"] | "";
    summary = doc["summary"] | "";
    showSummary(false);
  }

  void showSummary(const bool on) {
    showingSummary = on;
    setContent({{on ? "Summary, written by AI" : title, on ? summary : text}});
    setActions({on ? "Full article" : summary.empty() ? "Make a summary" : "Summary"});
  }

  void keep() const {
    JsonDocument doc;
    doc["text"] = text;
    doc["summary"] = summary;
    std::string body;
    serializeJson(doc, body);
    Bridge::store(path, body, time(nullptr));
  }
};

class AnswerScreen final : public PagedText {
  const std::string question;
  std::string sources;
  uint32_t ticket = 0;
  JobWatch job;

 public:
  AnswerScreen(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string question)
      : PagedText("PocketAnswer", "Answer", renderer, mappedInput), question(std::move(question)) {}

  void onEnter() override {
    PagedText::onEnter();
    JsonDocument body;
    body["op_id"] = Bridge::newOpId();
    body["question"] = question;
    std::string json;
    serializeJson(body, json);
    ticket = Bridge::get().send("POST", "/v1/ask", json);
    setContent({{question, ""}});
    setNote("Searching your articles");
  }

  void onExit() override {
    Bridge::get().cancel(ticket);
    job.stop();
    PagedText::onExit();
  }

 protected:
  void tick() override {
    Reply reply;
    if (Bridge::get().poll(ticket, reply)) {
      ticket = 0;
      JsonDocument doc;
      if (reply.ok() && !deserializeJson(doc, reply.body)) {
        for (JsonVariantConst s : doc["sources"].as<JsonArrayConst>()) {
          sources += (sources.empty() ? "" : "\n") + std::string(s.as<const char*>());
        }
        job.start(doc["job"] | "");
        setNote("The Mac is writing an answer. This takes about a minute.");
      } else {
        setNote(reply.error);
      }
    }
    bool ok = false;
    std::string text;
    if (job.poll(ok, text)) {
      setNote(ok ? "Written by AI from your articles" : text);
      if (ok) setContent({{question, text}, {"Articles used", sources}});
    }
  }
};

class ArticleList final : public PocketList {
  struct Article {
    std::string id, title;
  };
  std::vector<Article> articles;

 public:
  ArticleList(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : PocketList("PocketArticles", "Articles", renderer, mappedInput) {}

  void onEnter() override {
    PocketList::onEnter();
    fetch(PATH);
  }

 protected:
  void onData(JsonDocument& doc) override {
    std::vector<Row> next;
    articles.clear();
    next.push_back({.label = "Ask a question", .subtitle = "Answered by AI from these articles"});
    std::string lastKind;
    for (JsonVariantConst item : doc["items"].as<JsonArrayConst>()) {
      const std::string kind = item["kind"] | "";
      next.push_back({.label = item["title"] | "",
                      .subtitle = item["source"] | "",
                      .section = kind == lastKind ? nullptr : kind == "saved" ? "Saved by you" : "Research library"});
      articles.push_back({item["id"] | "", item["title"] | ""});
      lastKind = kind;
    }
    setRows(std::move(next));
  }

  void activateIndex(const int index) override {
    app.clearTapFlash();
    if (index > 0) {
      const Article& a = articles[index - 1];
      startActivityForResult(std::make_unique<ArticleScreen>(renderer, mappedInput, a.id, a.title),
                             [](const ActivityResult&) {});
      return;
    }
    startActivityForResult(
        std::make_unique<KeyboardEntryActivity>(renderer, mappedInput, "Your question", "", 500),
        [this](const ActivityResult& result) {
          const auto* typed = std::get_if<KeyboardResult>(&result.data);
          if (result.isCancelled || !typed || typed->text.size() < 3) return;
          startActivityForResult(std::make_unique<AnswerScreen>(renderer, mappedInput, typed->text),
                                 [](const ActivityResult&) {});
        });
  }
};
}  // namespace

Screen articlesApp(GfxRenderer& renderer, MappedInputManager& mappedInput) {
  return std::make_unique<ArticleList>(renderer, mappedInput);
}
}  // namespace pocketos
#endif
