#ifndef POCKETOS_WITHOUT_CHATS
#include "Apps.h"
#include "pocketos/ui/Confirm.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "pocketos/core/Config.h"
#include "pocketos/ui/PagedText.h"
#include "pocketos/ui/PocketList.h"

namespace pocketos {
namespace {

// Picks a ready answer or opens the keyboard. Returns KeyboardResult.
class ReplyPicker final : public PocketList {
  static constexpr const char* READY[] = {"Yes, go ahead", "Continue", "Give me a short summary", "Stop"};
  const bool busy;

 public:
  ReplyPicker(GfxRenderer& renderer, MappedInputManager& mappedInput, const bool busy)
      : PocketList("PocketReply", "Reply to Claude", renderer, mappedInput), busy(busy) {}

  void onEnter() override {
    PocketList::onEnter();
    std::vector<Row> next;
    next.push_back({.label = "Write a message"});
    for (const char* text : READY) {
      // A busy chat answers in a copy, so "Stop" would not stop the work in progress.
      if (busy && text == READY[3]) continue;
      next.push_back({.label = text, .section = next.size() == 1 ? "Ready answers" : nullptr});
    }
    setRows(std::move(next));
    if (busy) setNote("Claude is working in this chat. Your message is answered in a copy of it, and the work carries on.");
  }

 protected:
  void activateIndex(const int index) override {
    app.clearTapFlash();
    if (index > 0) {
      choose(rows[index].label);
      return;
    }
    startActivityForResult(
        std::make_unique<KeyboardEntryActivity>(renderer, mappedInput, "Message to Claude", "", 1000),
        [this](const ActivityResult& result) {
          if (result.isCancelled) return;
          const auto* typed = std::get_if<KeyboardResult>(&result.data);
          if (typed && typed->text.find_first_not_of(' ') != std::string::npos) choose(typed->text);
        });
  }

 private:
  void choose(const std::string& text) {
    setResult(KeyboardResult{text});
    finish();
  }
};

// A message whose answer had not arrived when its chat was closed. Kept in memory only: sending it by itself hours later
// could answer the wrong question, so the user decides.
struct Unsent {
  std::string path, title, body;
  uint32_t ticket = 0;
  std::string failed;  // why it was not sent
} unsent;

// An open chat looks for news by itself: often while Claude works, and not at all once nobody has touched the reader for
// a while, so Wi-Fi can switch off.
constexpr unsigned long NEWS_WORKING_MS = 4000;
constexpr unsigned long NEWS_MS = 10000;
constexpr unsigned long NEWS_FOR_MS = 5ul * 60 * 1000;
constexpr unsigned long LIST_NEWS_MS = 20000;

class ChatScreen final : public PagedText {
  const std::string path;
  std::string state;
  bool fullAccess = false;
  uint32_t readTicket = 0;
  std::string tag;  // names what is on the screen, or what the note has announced
  bool byItself = false;  // the request under way was not asked for by the user
  unsigned long readAt = 0;
  uint32_t sendTicket = 0;
  std::string sendBody;  // kept until the Mac has answered, so "Try again" repeats the same op_id
  JobWatch job;
  uint32_t stopTicket = 0;

 public:
  ChatScreen(GfxRenderer& renderer, MappedInputManager& mappedInput, const std::string& id, std::string title)
      : PagedText("PocketChat", std::move(title), renderer, mappedInput), path("/v1/sessions/" + id) {}

  void onEnter() override {
    PagedText::onEnter();
    if (unsent.path == path) {
      sendBody = std::move(unsent.body);
      if (Bridge::get().expects(unsent.ticket)) sendTicket = unsent.ticket;
      unsent = {};
    }
    showActions();
    reload();
  }

  void onExit() override {
    Bridge::get().cancel(readTicket);
    if (!sendBody.empty()) {
      Bridge::get().cancel(unsent.ticket);
      unsent = {path, title, sendBody, sendTicket, {}};
    }
    Bridge::get().cancel(stopTicket);
    job.stop();
    PagedText::onExit();
  }

 protected:
  void tick() override {
    Reply reply;
    if (Bridge::get().poll(readTicket, reply)) {
      readTicket = 0;
      readAt = millis();
      onMessages(reply);
    }
    const bool working = state == "working" || job.active();
    if (!readTicket && !sendTicket && hasContent() && millis() - readAt > (working ? NEWS_WORKING_MS : NEWS_MS) &&
        sinceTouch() < NEWS_FOR_MS * (working ? 2 : 1)) {
      byItself = true;
      readTicket = Bridge::get().send("GET", path + "/messages?have=" + tag);
    }
    if (Bridge::get().poll(sendTicket, reply)) {
      sendTicket = 0;
      onSent(reply);
    }
    if (Bridge::get().poll(stopTicket, reply)) {
      stopTicket = 0;
      if (reply.ok()) {
        job.stop();
        reload();
      } else {
        setNote(reply.error);
      }
      showActions();
    }
    bool ok = false;
    std::string text;
    if (job.poll(ok, text)) {
      if (ok) {
        reload();
      } else {
        setNote(text);
      }
      showActions();
    }
  }

  void onAction(const int index) override {
    if (index == 1 || !config().canSend()) {
      reload(true);
    } else if (index == 2) {
      confirmStop();
    } else if (!sendBody.empty()) {
      deliver();
    } else if (!sending()) {
      startActivityForResult(std::make_unique<ReplyPicker>(renderer, mappedInput, state == "working"),
                             [this](const ActivityResult& result) {
                               const auto* picked = std::get_if<KeyboardResult>(&result.data);
                               if (!result.isCancelled && picked) confirmSend(picked->text);
                             });
    }
  }

 private:
  bool sending() const { return sendTicket != 0 || job.active(); }

  void showActions() {
    if (!config().canSend()) {
      setActions({"Update"});
    } else if (sending()) {
      setActions({"Waiting", "Update", "Stop"});
    } else if (state == "working") {
      setActions({sendBody.empty() ? "Reply" : "Try again", "Update", "Stop"});
    } else {
      setActions({sendBody.empty() ? "Reply" : "Try again", "Update"});
    }
  }

  void reload(const bool asked = false) {
    Bridge::get().cancel(readTicket);
    byItself = false;
    readTicket = Bridge::get().send("GET", path + "/messages");
    if (asked || !hasContent()) setNote(hasContent() ? "Updating" : "Loading from the Mac");
  }

  void onMessages(const Reply& reply) {
    JsonDocument doc;
    if (!reply.ok() || deserializeJson(doc, reply.body)) {
      if (byItself) return;  // the next look may succeed
      setNote(reply.ok() ? "The Mac sent an answer this reader cannot read." : reply.error);
      return;
    }
    if (doc["same"] | false) return;
    tag = doc["tag"] | "";
    state = doc["state"] | "";
    if (byItself && readingBack()) {
      setNote("There is something new. Tap Update to see it.");
      showActions();
      return;
    }
    fullAccess = doc["full_access"] | false;
    std::vector<Block> next;
    for (JsonVariantConst item : doc["items"].as<JsonArrayConst>()) {
      const std::string ago = item["ago"] | "";
      next.push_back({std::string(item["who"] | "") + (ago.empty() ? "" : ", " + ago), item["text"] | ""});
    }
    const size_t newest = next.empty() ? 0 : next.size() - 1;
    const bool empty = next.empty();
    setContent(std::move(next), newest);
    const std::string detail = doc["detail"] | "";
    if (empty) {
      setNote("No messages yet.");
    } else if (job.active()) {
      setNote("Sent. You can leave this screen while Claude works.");
    } else if (state == "working") {
      setNote("Claude is working");
    } else if (state == "waiting") {
      setNote(detail.empty() ? "Claude is waiting for you" : detail);
    } else {
      setNote(config().canSend() ? "" : "Replies are off. You can read only.");
    }
    showActions();
  }

  void confirmSend(const std::string& text) {
    std::string body = text + "\n\nThis goes to the chat: " + title;
    if (fullAccess) body += "\n\nThis chat can change files on the Mac without asking.";
    startActivityForResult(
        std::make_unique<Confirm>(renderer, mappedInput, "Send to Claude?", body, "Cancel", "Send"),
        [this, text](const ActivityResult& result) {
          if (result.isCancelled) return;
          JsonDocument doc;
          doc["op_id"] = Bridge::newOpId();
          doc["text"] = text;
          sendBody.clear();
          serializeJson(doc, sendBody);
          deliver();
        });
  }

  void confirmStop() {
    if (stopTicket) return;
    startActivityForResult(std::make_unique<Confirm>(renderer, mappedInput, "Stop Claude?",
                                                                  "Work done so far stays as it is.", "Cancel", "Stop"),
                           [this](const ActivityResult& result) {
                             if (result.isCancelled) return;
                             JsonDocument doc;
                             doc["op_id"] = Bridge::newOpId();
                             std::string body;
                             serializeJson(doc, body);
                             stopTicket = Bridge::get().send("POST", path + "/stop", body);
                             setNote("Stopping");
                           });
  }

  void deliver() {
    if (sending()) return;
    sendTicket = Bridge::get().send("POST", path + "/send", sendBody);
    setNote("Sending");
    showActions();
  }

  void onSent(const Reply& reply) {
    JsonDocument doc;
    if (reply.ok() && !deserializeJson(doc, reply.body)) {
      sendBody.clear();
      job.start(doc["job"] | "");
      setNote("Sent. You can leave this screen while Claude works.");
    } else {
      if (reply.status >= 400 && reply.status < 500) sendBody.clear();  // refused: the same message cannot succeed
      setNote(reply.error.empty() ? "Not sent." : "Not sent. " + reply.error);
    }
    showActions();
  }
};

// Choose a folder, write the first message, and the Mac starts a new chat there. Returns its id as KeyboardResult.
class NewChat final : public PocketList {
  std::vector<std::string> ids, names;
  bool plan = true;
  std::string body;  // kept after a lost answer, so a second try cannot start a second chat
  size_t bodyFor = 0;  // the folder it was written for
  uint32_t ticket = 0;
  unsigned long askAgainAt = 0;

 public:
  NewChat(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : PocketList("PocketNewChat", "New chat", renderer, mappedInput) {}

  void onEnter() override {
    PocketList::onEnter();
    fetch("/v1/workspaces");
  }
  void onExit() override {
    Bridge::get().cancel(ticket);
    PocketList::onExit();
  }
  bool preventAutoSleep() override { return ticket != 0 || askAgainAt != 0 || PocketList::preventAutoSleep(); }

 protected:
  void onData(JsonDocument& doc) override {
    ids.clear();
    names.clear();
    for (JsonVariantConst item : doc["items"].as<JsonArrayConst>()) {
      ids.push_back(item["id"] | "");
      names.push_back(item["name"] | "");
    }
    showRows();
  }

  void tick() override {
    Reply reply;
    if (askAgainAt && static_cast<long>(millis() - askAgainAt) >= 0) {
      askAgainAt = 0;
      start();
    }
    if (!Bridge::get().poll(ticket, reply)) return;
    ticket = 0;
    if (reply.status == 202) {  // the Mac is still starting it; the same op_id asks for the result
      askAgainAt = millis() + 2000;
      return;
    }
    JsonDocument doc;
    if (reply.ok() && !deserializeJson(doc, reply.body)) {
      setResult(KeyboardResult{doc["id"] | ""});
      finish();
      return;
    }
    if (reply.status) body.clear();
    setNote(reply.status ? reply.error : reply.error + " Tap the folder to try again.");
  }

  void activateIndex(const int index) override {
    app.clearTapFlash();
    if (ticket || askAgainAt) return;
    if (index == 0) {
      plan = !plan;
      showRows();
      return;
    }
    const size_t at = index - 1;
    if (!body.empty() && at == bodyFor) {
      start();
      return;
    }
    startActivityForResult(
        std::make_unique<KeyboardEntryActivity>(renderer, mappedInput, "First message", "", 1000),
        [this, at](const ActivityResult& result) {
          const auto* typed = std::get_if<KeyboardResult>(&result.data);
          if (result.isCancelled || !typed || typed->text.find_first_not_of(' ') == std::string::npos) return;
          confirm(at, typed->text);
        });
  }

 private:
  void showRows() {
    std::vector<Row> next;
    next.push_back({.label = "Plan first, change nothing", .toggle = true, .checked = plan});
    for (const auto& name : names) next.push_back({.label = name, .section = next.size() == 1 ? "Start in" : nullptr});
    setRows(std::move(next));
  }

  void confirm(const size_t at, const std::string& text) {
    startActivityForResult(
        std::make_unique<Confirm>(renderer, mappedInput, "Start in " + names[at] + "?",
                                               plan ? text : text + "\n\nClaude may change files in this folder.", "Cancel",
                                               "Start"),
        [this, at, text](const ActivityResult& result) {
          if (result.isCancelled) return;
          JsonDocument doc;
          doc["op_id"] = Bridge::newOpId();
          doc["workspace"] = ids[at];
          doc["text"] = text;
          doc["plan"] = plan;
          body.clear();
          bodyFor = at;
          serializeJson(doc, body);
          start();
        });
  }

  void start() {
    ticket = Bridge::get().send("POST", "/v1/sessions", body);
    setNote("Starting the chat on the Mac");
  }
};

class ChatList final : public PocketList {
  struct Session {
    std::string id, title;
  };
  std::vector<Session> sessions;
  unsigned long openedAt = 0;
  unsigned long askedAt = 0;

  void load() {
    askedAt = millis();
    fetch("/v1/sessions");
  }

 public:
  ChatList(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : PocketList("PocketChats", "Claude chats", renderer, mappedInput) {}

  void onEnter() override {
    PocketList::onEnter();
    openedAt = millis();
    load();
  }

 protected:
  void tick() override {
    Reply reply;
    if (Bridge::get().poll(unsent.ticket, reply)) {
      unsent.ticket = 0;
      if (reply.ok()) {
        unsent = {};
      } else {
        unsent.failed = "Your message to \"" + unsent.title + "\" was not sent. Open that chat to try again.";
      }
    }
    if (!unsent.failed.empty()) setNote(unsent.failed);  // stays until the chat is opened
    if (millis() - askedAt > LIST_NEWS_MS && millis() - openedAt < NEWS_FOR_MS) load();
  }

  void onData(JsonDocument& doc) override {
    static constexpr struct {
      const char *state, *heading;
    } GROUPS[] = {{"waiting", "Waiting for you"}, {"working", "Working"}, {"idle", "Finished"}};
    std::vector<Row> next;
    sessions.clear();
    if (config().canSend()) {
      next.push_back({.label = "New chat"});
      sessions.push_back({"", NEW_CHAT});
    }
    const size_t before = next.size();
    for (const auto& group : GROUPS) {
      bool first = true;
      for (JsonVariantConst item : doc["items"].as<JsonArrayConst>()) {
        if (std::string(item["state"] | "idle") != group.state) continue;
        std::string about = item["detail"] | "";
        if (about.empty()) about = item["last"] | "";
        if (about.empty()) about = item["project"] | "";
        next.push_back({.label = item["title"] | "Untitled",
                        .subtitle = about,
                        .value = item["ago"] | "",
                        .section = first ? group.heading : nullptr});
        sessions.push_back({(item["chat"] | true) ? item["id"] | "" : "", item["title"] | "Untitled"});
        first = false;
      }
    }
    if (next.size() == before) setNote("No Claude chats on the Mac.");
    setRows(std::move(next));
  }

  void activateIndex(const int index) override {
    app.clearTapFlash();
    const Session s = sessions[index];
    if (s.id.empty() && s.title == NEW_CHAT) {
      startActivityForResult(std::make_unique<NewChat>(renderer, mappedInput), [this](const ActivityResult& result) {
        const auto* made = std::get_if<KeyboardResult>(&result.data);
        if (result.isCancelled || !made || made->text.empty()) {
          fetch("/v1/sessions");  // it may have started all the same
          return;
        }
        openChat(made->text, "New chat");
      });
      return;
    }
    if (s.id.empty()) {
      setNote("The Mac shares only the state of this one, not its messages.");
      return;
    }
    openChat(s.id, s.title);
  }

 private:
  static constexpr const char* NEW_CHAT = "\n";  // no session title holds a line break

  void openChat(const std::string& id, const std::string& title) {
    startActivityForResult(std::make_unique<ChatScreen>(renderer, mappedInput, id, title),
                           [this](const ActivityResult&) {
                             openedAt = millis();
                             load();
                           });
  }
};
}  // namespace

Screen chatsApp(GfxRenderer& renderer, MappedInputManager& mappedInput) {
  return std::make_unique<ChatList>(renderer, mappedInput);
}
}  // namespace pocketos
#endif
