#pragma once
#include <atomic>
#include <cstdint>
#include <ctime>
#include <deque>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace freeink {
class SecureHttpClient;
}

// The connection to the Mac. One background task owns Wi-Fi and TLS, so screens never wait for the network. It starts
// with the first request, and switches Wi-Fi off and ends after a short idle time.
namespace pocketos {

struct Reply {
  int status = 0;  // HTTP status, or 0 when the Mac was not reached
  std::string body;
  std::string error;  // plain sentence for the screen; empty on success
  bool kept = false;  // not delivered, but stored for the next connection
  bool ok() const { return status >= 200 && status < 300; }
};

class Bridge {
 public:
  static Bridge& get();

  enum class Keep : uint8_t {
    Nothing,
    Answer,  // a good answer stays on the SD card for offline use
    Change,  // an undelivered change is repeated at the next connection; its op_id makes a repeat harmless
  };
  // Queues a request and returns its ticket.
  uint32_t send(const char* method, std::string path, std::string body = {}, Keep keep = Keep::Nothing);
  // Brings the SD card's copy of `path` up to date behind everything else, so the next screen opens with fresh data.
  void prefetch(std::string path);
  // True once after a change was sent to the Mac, so Home knows its numbers are out of date.
  bool takeChanged() { return std::exchange(changed, false); }
  // Copies a file from the Mac to the SD card. The file appears under `target` only when it has arrived whole.
  uint32_t download(std::string path, std::string target);
  // Bytes of the running download so far.
  uint32_t received() const { return receivedBytes.load(); }
  // True once, when the answer for `ticket` is ready.
  bool poll(uint32_t ticket, Reply& out);
  // The caller no longer wants the answer. A running download stops. A change still takes effect on the Mac.
  void cancel(uint32_t ticket);
  // False when no answer will come for `ticket`, for example after release().
  bool expects(uint32_t ticket);

  // The last answer stored with Keep::Answer.
  static bool cached(const std::string& path, std::string& body, time_t& when);
  static void store(const std::string& path, const std::string& body, time_t when);

  // Stops work and switches Wi-Fi off. Call before sleep and before any screen that uses Wi-Fi itself. Never call
  // while holding the RenderLock: the worker may need it to finish.
  void release();

  static std::string newOpId();

 private:
  struct Server {
    std::string host;
    uint16_t port = 0;
    std::string token;
    std::string away;  // the same Mac's name on the internet, or empty
    bool operator==(const Server& o) const { return host == o.host && port == o.port && token == o.token; }
  };
  struct Request {
    uint32_t ticket;
    std::string method, path, body;
    Keep keep;
    std::string target;  // a download's file, otherwise empty
    Server server;  // copied when queued, so the worker never touches config()
    bool unwanted = false;  // cancelled while queued: deliver it, but keep no answer
    bool behind = false;  // a prefetch: every other request goes first
  };
  struct Done {
    uint32_t ticket;
    Reply reply;
  };

  uint32_t enqueue(Request&& request);
  static void taskEntry(void* self);
  void work();
  void runRequest(freeink::SecureHttpClient& http, const Request& request, Reply& reply);
  bool exchange(freeink::SecureHttpClient& http, const Server& server, const std::string& method, const std::string& path,
                const std::string& body, Reply& reply, const std::string& target = {});
  void adoptFoundAddress();
  bool joinWifi(std::string& error);
  bool findMac(std::string& host, uint16_t& port, int attempts);
  static bool sameNetwork(const std::string& host);
  static bool answers(const Server& server);
  // Delivers the request over the local network or the internet, whichever reaches the Mac.
  bool reach(freeink::SecureHttpClient& http, const Request& request, Reply& reply);
  bool sendKept(freeink::SecureHttpClient& http, const Server& server);
  static bool keepChange(const Request& request);
  bool stopping();
  bool abandoned();

  std::mutex mutex;
  std::deque<Request> queue;
  std::vector<Done> done;
  bool changed = false;  // main loop only
  uint32_t lastTicket = 0;
  uint32_t activeTicket = 0;
  bool running = false;
  bool stop = false;
  std::atomic<uint32_t> receivedBytes{0};
  Server movedFrom, movedTo;  // set by the worker when the Mac has a new address, saved by the next poll()

  // Worker task only.
  std::string ca;
  enum class Route : uint8_t { Unknown, Home, Away };
  Route route = Route::Unknown;  // how the Mac was reached since Wi-Fi was joined
  bool clockChecked = false;
  bool keptChecked = false;
};

}  // namespace pocketos
