#include "Bridge.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <HalClock.h>
#include <HalPowerManager.h>
#include <HalStorage.h>
#include <Logging.h>
#include <NetworkUdp.h>
#include <SecureHttpClient.h>
#include <TrustedTime.h>
#include <WiFi.h>
#include <esp_random.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <algorithm>
#include <optional>
#include <string_view>
#include <utility>

#include "WifiCredentialStore.h"
#include "activities/RenderLock.h"
#include "pocketos/core/Config.h"
#ifndef SIMULATOR
#include <esp_bt.h>

#include "network/WifiPowerSaveGuard.h"
#endif

namespace pocketos {
namespace {
constexpr unsigned long IDLE_MS = 180000;  // the next tap then skips joining Wi-Fi and the TLS handshake
constexpr unsigned long JOIN_MS = 10000;
constexpr unsigned long DIRECT_JOIN_MS = 4000;
constexpr uint32_t HTTP_TIMEOUT_MS = 12000;
constexpr size_t MAX_REPLY = 256 * 1024;
constexpr size_t MAX_OUTBOX = 64 * 1024;
constexpr uint32_t STACK_BYTES = 24 * 1024;  // as the loop task, which upstream's TLS requests run on
constexpr uint16_t DISCOVERY_PORT = 8792;
constexpr time_t CERT_EPOCH = 1796083200;  // 1 Dec 2026: an earlier clock fails every certificate

std::string cacheFile(const std::string& path) {
  uint64_t h = 1469598103934665603ull;  // FNV-1a
  for (const char c : path) h = (h ^ static_cast<uint8_t>(c)) * 1099511628211ull;
  char name[64];
  snprintf(name, sizeof(name), "%s/%08lx%08lx.txt", CACHE_DIR, static_cast<unsigned long>(h >> 32),
           static_cast<unsigned long>(h & 0xffffffff));
  return name;
}

std::string serverSays(const Reply& reply) {
  JsonDocument doc;
  if (!deserializeJson(doc, reply.body)) {
    const char* text = doc["error"];
    if (text && *text) return text;
  }
  return "The Mac answered with error " + std::to_string(reply.status) + ".";
}

#ifndef SIMULATOR
// The access point of the last connection. Joining it directly skips the scan of every channel. Kept in deep sleep.
struct LastAp {
  static constexpr uint32_t VALID = 0x504F4150;
  uint32_t valid;
  uint32_t network;
  uint8_t bssid[6];
  uint8_t channel;
};
RTC_NOINIT_ATTR LastAp lastAp;

uint32_t hashOf(const std::string& text) {
  uint32_t h = 2166136261u;
  for (const char c : text) h = (h ^ static_cast<uint8_t>(c)) * 16777619u;
  return h;
}
#endif

void wifiOff() {
  if (WiFi.getMode() == WIFI_MODE_NULL) return;
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
}
}  // namespace

Bridge& Bridge::get() {
  static Bridge instance;
  return instance;
}

std::string Bridge::newOpId() {
  char id[24];
  snprintf(id, sizeof(id), "r%08lx%08lx", static_cast<unsigned long>(esp_random()),
           static_cast<unsigned long>(esp_random()));
  return id;
}

uint32_t Bridge::send(const char* method, std::string path, std::string body, const Keep keep) {
  if (keep == Keep::Change || path.compare(0, 13, "/v1/sessions/") == 0 || path == "/v1/sessions") {
    changed |= std::string_view(method) != "GET";
  }
  return enqueue({0, method, std::move(path), std::move(body), keep, {}, {}});
}

void Bridge::prefetch(std::string path) {
  Request request{0, "GET", std::move(path), {}, Keep::Answer, {}, {}};
  request.unwanted = true;
  request.behind = true;
  enqueue(std::move(request));
}

uint32_t Bridge::download(std::string path, std::string target) {
  receivedBytes = 0;
  return enqueue({0, "GET", std::move(path), {}, Keep::Nothing, std::move(target), {}});
}

uint32_t Bridge::enqueue(Request&& request) {
  std::lock_guard guard(mutex);
  const uint32_t ticket = ++lastTicket;
  const Config& c = config();
  request.ticket = ticket;
  request.server = {c.host, c.port, c.token, c.away};
  if (!movedTo.host.empty() && request.server == movedFrom) {
    request.server.host = movedTo.host;
    request.server.port = movedTo.port;
  }
  const auto place = request.behind ? queue.end()
                                    : std::find_if(queue.begin(), queue.end(), [](const Request& r) { return r.behind; });
  const bool wanted = !request.unwanted;
  queue.insert(place, std::move(request));
  if (!running) {
    running = true;
    if (xTaskCreatePinnedToCore(&Bridge::taskEntry, "pocket-net", STACK_BYTES, this, 1, nullptr, 0) != pdPASS) {
      running = false;
      std::erase_if(queue, [ticket](const Request& r) { return r.ticket == ticket; });
      if (wanted) done.push_back({ticket, {0, {}, "Not enough memory. Restart the reader."}});
    }
  }
  return ticket;
}

bool Bridge::poll(const uint32_t ticket, Reply& out) {
  if (!ticket) return false;
  adoptFoundAddress();
  std::lock_guard guard(mutex);
  const auto it = std::find_if(done.begin(), done.end(), [ticket](const Done& d) { return d.ticket == ticket; });
  if (it == done.end()) return false;
  out = std::move(it->reply);
  done.erase(it);
  return true;
}

void Bridge::adoptFoundAddress() {
  Server from, to;
  {
    std::lock_guard guard(mutex);
    if (movedTo.host.empty()) return;
    from = std::exchange(movedFrom, {});
    to = std::exchange(movedTo, {});
  }
  Config& c = config();
  if (!(Server{c.host, c.port, c.token, {}} == from)) return;  // paired again or forgotten meanwhile
  RenderLock lock;
  c.host = to.host;
  c.port = to.port;
  if (c.paired()) c.save();
}

void Bridge::cancel(const uint32_t ticket) {
  if (!ticket) return;
  std::lock_guard guard(mutex);
  std::erase_if(done, [ticket](const Done& d) { return d.ticket == ticket; });
  // Only reads are dropped from the queue. A change the user confirmed is still delivered.
  std::erase_if(queue, [ticket](const Request& r) { return r.ticket == ticket && r.method == "GET"; });
  for (auto& r : queue) {
    if (r.ticket == ticket) r.unwanted = true;
  }
  if (activeTicket == ticket) activeTicket = 0;
}

bool Bridge::expects(const uint32_t ticket) {
  if (!ticket) return false;
  std::lock_guard guard(mutex);
  return activeTicket == ticket || std::any_of(queue.begin(), queue.end(), [&](const Request& r) { return r.ticket == ticket; }) ||
         std::any_of(done.begin(), done.end(), [&](const Done& d) { return d.ticket == ticket; });
}

bool Bridge::cached(const std::string& path, std::string& body, time_t& when) {
  RenderLock lock;
  const std::string file = cacheFile(path);
  std::string text;
  if (!Storage.exists(file.c_str()) || !Storage.readFileToString("POCKET", file, MAX_REPLY, text)) return false;
  const size_t eol = text.find('\n');
  if (eol == text.npos) return false;
  when = static_cast<time_t>(strtoll(text.c_str(), nullptr, 10));
  body = text.substr(eol + 1);
  return true;
}

void Bridge::store(const std::string& path, const std::string& body, const time_t when) {
  RenderLock lock;
  if (!Storage.ensureDirectoryExists(DIR) || !Storage.ensureDirectoryExists(CACHE_DIR)) return;
  writeSafely(cacheFile(path).c_str(), std::to_string(static_cast<long long>(when)) + "\n" + body);
}

bool Bridge::keepChange(const Request& request) {
  RenderLock lock;
  std::string text;
  if (Storage.exists(OUTBOX_FILE) && !Storage.readFileToString("POCKET", OUTBOX_FILE, MAX_OUTBOX, text)) return false;
  JsonDocument doc;
  doc["m"] = request.method;
  doc["p"] = request.path;
  doc["b"] = request.body;
  std::string line;
  serializeJson(doc, line);
  if (text.size() + line.size() + 1 > MAX_OUTBOX) return false;
  return Storage.ensureDirectoryExists(DIR) && writeSafely(OUTBOX_FILE, text + line + "\n");
}

bool Bridge::stopping() {
  std::lock_guard guard(mutex);
  return stop;
}

// Worker only, while a download runs: true once its screen has gone.
bool Bridge::abandoned() {
  std::lock_guard guard(mutex);
  return stop || activeTicket == 0;
}

void Bridge::release() {
  {
    std::lock_guard guard(mutex);
    stop = true;
  }
  const unsigned long start = millis();
  while (millis() - start < 30000) {
    {
      std::lock_guard guard(mutex);
      if (!running) break;
    }
    delay(20);
  }
  // Only now, so a change that was on its way is stored before the ones made after it.
  std::deque<Request> unsent;
  {
    std::lock_guard guard(mutex);
    unsent.swap(queue);
    done.clear();
  }
  for (const auto& request : unsent) {
    if (request.keep == Keep::Change && !keepChange(request)) LOG_ERR("POCKET", "Change lost: %s", request.path.c_str());
  }
  std::lock_guard guard(mutex);
  stop = false;
  if (running) {
    LOG_ERR("POCKET", "Network task did not stop");
    return;
  }
  wifiOff();
}

void Bridge::taskEntry(void* self) {
  static_cast<Bridge*>(self)->work();
#ifndef SIMULATOR
  vTaskDelete(nullptr);
#endif
}

void Bridge::work() {
  freeink::SecureHttpClient http;
  http.setTimeout(HTTP_TIMEOUT_MS);
  http.setReuse(true);
  http.setUserAgent("PocketOS");
  ca.clear();
  keptChecked = false;
  unsigned long idleSince = millis();
  while (true) {
    Request request{};
    {
      std::lock_guard guard(mutex);
      if (!stop && !queue.empty()) {
        request = std::move(queue.front());
        queue.pop_front();
        activeTicket = request.unwanted ? 0 : request.ticket;
      }
    }
    if (!request.ticket) {
      if (!stopping() && millis() - idleSince < IDLE_MS) {
        vTaskDelay(pdMS_TO_TICKS(10));
        continue;
      }
      http.end();
      wifiOff();
      std::lock_guard guard(mutex);
      if (!stop && !queue.empty()) continue;  // asked for something while Wi-Fi was going down
      running = false;
      return;
    }
    Reply reply;
    {
      HalPowerManager::Lock fullSpeed;
      runRequest(http, request, reply);
      if ((reply.status == 0 || reply.status >= 500) && request.keep == Keep::Change) {
        reply.kept = keepChange(request);
        keptChecked = false;
      }
    }
    idleSince = millis();
    std::lock_guard guard(mutex);
    // The Mac is out of reach: what was only meant to save time later must not hold up the next tap.
    if (reply.status == 0) std::erase_if(queue, [](const Request& r) { return r.behind; });
    if (activeTicket == request.ticket && !stop) done.push_back({request.ticket, std::move(reply)});
    activeTicket = 0;
  }
}

bool Bridge::joinWifi(std::string& error) {
  if (WiFi.status() == WL_CONNECTED) return true;
  route = Route::Unknown;
  std::vector<WifiCredential> networks;
  {
    RenderLock lock;
    WIFI_STORE.loadFromFile();
  }
  const std::string last = WIFI_STORE.getLastConnectedSsid();
  for (size_t i = 0; i < WIFI_STORE.getCredentialCount(); i++) {
    if (auto c = WIFI_STORE.getCredentialAt(i)) {
      networks.insert(c->ssid == last ? networks.begin() : networks.end(), std::move(*c));
    }
  }
  if (networks.empty()) {
    error = "Choose your Wi-Fi network first, in Pocket settings.";
    return false;
  }
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
#ifndef SIMULATOR
  for (const auto& network : networks) {
    if (lastAp.valid != LastAp::VALID || lastAp.network != hashOf(network.ssid)) continue;
    const char* password = network.password.empty() ? nullptr : network.password.c_str();
    WiFi.begin(network.ssid.c_str(), password, lastAp.channel, lastAp.bssid);
    const unsigned long start = millis();
    while (millis() - start < DIRECT_JOIN_MS) {
      if (stopping()) return false;
      if (WiFi.status() == WL_CONNECTED) return true;
      vTaskDelay(pdMS_TO_TICKS(20));
    }
    lastAp.valid = 0;  // it moved or is off: search as usual
    break;
  }
#endif
  for (const auto& network : networks) {
    WiFi.disconnect();
    WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);
    WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);
    if (network.password.empty()) {
      WiFi.begin(network.ssid.c_str());
    } else {
      WiFi.begin(network.ssid.c_str(), network.password.c_str());
    }
    const unsigned long start = millis();
    while (millis() - start < JOIN_MS) {
      if (stopping()) return false;
      if (WiFi.status() == WL_CONNECTED) {
#ifndef SIMULATOR
        if (const uint8_t* bssid = WiFi.BSSID()) {
          std::copy_n(bssid, 6, lastAp.bssid);
          lastAp.channel = static_cast<uint8_t>(WiFi.channel());
          lastAp.network = hashOf(network.ssid);
          lastAp.valid = LastAp::VALID;
        }
#endif
        return true;
      }
      vTaskDelay(pdMS_TO_TICKS(20));
    }
  }
  error = "Could not join your Wi-Fi.";
  return false;
}

// The Mac's address can change. Its certificate, not this answer, decides whether it is trusted.
bool Bridge::findMac(std::string& host, uint16_t& port, const int attempts) {
  NetworkUDP udp;
  if (!udp.begin(DISCOVERY_PORT)) return false;
  static constexpr char ASK[] = "POCKETOS?1";
  bool found = false;
  for (int attempt = 0; attempt < attempts && !found && !stopping(); attempt++) {
    udp.beginPacket(IPAddress(255, 255, 255, 255), DISCOVERY_PORT);
    udp.write(reinterpret_cast<const uint8_t*>(ASK), sizeof(ASK) - 1);
    udp.endPacket();
    const unsigned long start = millis();
    while (millis() - start < 700 && !found) {
      if (udp.parsePacket() > 0) {
        char text[96] = {};
        const int n = udp.read(text, sizeof(text) - 1);
        JsonDocument doc;
        if (n > 0 && !deserializeJson(doc, text, n) && doc["pocketos"] == 1) {
          host = udp.remoteIP().toString().c_str();
          port = doc["port"] | 8791;
          found = true;
        }
      }
      vTaskDelay(pdMS_TO_TICKS(20));
    }
  }
  udp.stop();
  return found;
}

// Whether `host` is an address on the network this reader has joined.
bool Bridge::sameNetwork(const std::string& host) {
#ifdef SIMULATOR
  return !getenv("POCKET_SIM_AWAY");
#else
  IPAddress mac;
  if (!mac.fromString(host.c_str())) return false;
  const uint32_t mask = WiFi.subnetMask();
  return (static_cast<uint32_t>(mac) & mask) == (static_cast<uint32_t>(WiFi.localIP()) & mask);
#endif
}

// A short knock, so that an address nobody has does not cost the long timeout of a full request.
bool Bridge::answers(const Server& server) {
#ifdef SIMULATOR
  return true;
#else
  NetworkClient knock;
  const bool open = knock.connect(server.host.c_str(), server.port, 1200);
  knock.stop();
  return open;
#endif
}

bool Bridge::reach(freeink::SecureHttpClient& http, const Request& request, Reply& reply) {
  const auto over = [&] {  // nothing more to try: no longer wanted, or part of the file is already here
    return request.target.empty() ? stopping() : abandoned() || receivedBytes > 0;
  };
  const auto deliver = [&](const Server& server) {
    return (request.path == "/v1/pair" || sendKept(http, server)) &&
           exchange(http, server, request.method, request.path, request.body, reply, request.target);
  };
  const Server& home = request.server;
  Server away{home.away, 443, home.token, {}};
  if (const size_t colon = away.host.find(':'); colon != away.host.npos) {
    away.port = static_cast<uint16_t>(atoi(away.host.c_str() + colon + 1));
    away.host.resize(colon);
  }
  const bool canAway = !away.host.empty() && request.path != "/v1/pair";  // a new reader connects at home only
  const Route before = route;
  bool near = true;
  if (canAway && before == Route::Away) {
    if (deliver(away)) return true;
  } else {
    near = !canAway || before == Route::Home || sameNetwork(home.host);
    if (near && (!canAway || before == Route::Home || answers(home)) && deliver(home)) {
      route = Route::Home;
      return true;
    }
  }
  route = Route::Unknown;
  if (over()) return false;
  Server found = home;
  if (findMac(found.host, found.port, near ? 2 : 1) && (!(found == home) || before == Route::Away)) {
    if (deliver(found)) {
      route = Route::Home;
      if (found == home) return true;
      std::lock_guard guard(mutex);
      movedFrom = home;
      movedTo = found;
      for (auto& waiting : queue) {
        if (!(waiting.server == home)) continue;
        waiting.server.host = found.host;
        waiting.server.port = found.port;
      }
      return true;
    }
    if (over()) return false;
  }
  if (!canAway || before == Route::Away || over() || !deliver(away)) return false;
  route = Route::Away;
  return true;
}

bool Bridge::exchange(freeink::SecureHttpClient& http, const Server& server, const std::string& method, const std::string& path,
                      const std::string& body, Reply& reply, const std::string& target) {
  reply = {};
  HalFile file;
  const std::string partial = target + ".part";
  bool written = true;
  if (!target.empty()) {
    receivedBytes = 0;
    const std::string folder = target.substr(0, target.rfind('/'));
    if (!Storage.ensureDirectoryExists(folder.c_str()) || !Storage.openFileForWrite("POCKET", partial, file)) {
      reply.status = 507;
      reply.error = "The SD card could not be written.";
      return true;
    }
  }
  if (!http.begin("https://" + server.host + ":" + std::to_string(server.port) + path)) return false;
  http.addHeader("Accept", "application/json");
  if (!server.token.empty()) http.addHeader("Authorization", "Bearer " + server.token);
  if (method != "GET") http.addHeader("Content-Type", "application/json");
  const int status = http.sendRequest(
      method.c_str(), reinterpret_cast<const uint8_t*>(body.data()), body.size(),
      [&](const uint8_t* data, const size_t len) {
        if (file) {
          receivedBytes += len;
          return written = file.write(data, len) == len;
        }
        if (reply.body.size() + len > MAX_REPLY) return false;
        reply.body.append(reinterpret_cast<const char*>(data), len);
        return true;
      },
      [this, &target] { return target.empty() ? stopping() : abandoned(); });
  if (status <= 0 || !http.responseComplete()) {
    http.end();
    reply.body.clear();
    if (!target.empty()) {
      file.close();
      Storage.remove(partial.c_str());
      if (!written) {
        reply.status = 507;
        reply.error = "The SD card is full or could not be written.";
        return true;
      }
    }
    return false;
  }
  reply.status = status;
  if (!target.empty()) {
    file.close();
    if (!reply.ok()) {
      Storage.readFileToString("POCKET", partial, 2048, reply.body);  // the Mac's reason
      Storage.remove(partial.c_str());
    } else if (!Storage.replaceFile(partial.c_str(), target.c_str())) {
      reply.status = 507;
      reply.error = "The SD card could not be written.";
    }
  }
  return true;
}

void Bridge::runRequest(freeink::SecureHttpClient& http, const Request& request, Reply& reply) {
  const Server& server = request.server;
  if (!request.target.empty()) receivedBytes = 0;
  if (server.host.empty() || (server.token.empty() && request.path != "/v1/pair")) {
    reply.error = "Open Settings on the home screen to connect this reader to your Mac.";
    return;
  }
  if (ca.empty()) {
    RenderLock lock;
    if (!Storage.exists(CA_FILE) || !Storage.readFileToString("POCKET", CA_FILE, 8192, ca) || ca.empty()) {
      ca.clear();
      reply.error = "The file .pocketos/ca.pem is missing from the SD card.";
      return;
    }
    http.setCACert(ca.c_str());  // without this, the client refuses every https address
  }
  if (!joinWifi(reply.error)) return;
#ifndef SIMULATOR
  // Full radio power while a request runs. With Bluetooth on, the radio must keep its sleep mode.
  std::optional<WifiPowerSaveGuard> fullRadio;
  if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_IDLE) fullRadio.emplace();
#endif
  if (!clockChecked) {
    clockChecked = true;
    if (time(nullptr) < CERT_EPOCH && trustedtime::syncNow(6000)) halClock.syncFromNTP();
  }
  const bool reached = reach(http, request, reply);
  if (!reached && !request.target.empty() && receivedBytes > 0) {
    reply.error = "The copy stopped partway. Tap the file to try again.";
    return;
  }
  if (!reached) {
    reply.error = time(nullptr) < CERT_EPOCH ? "The reader's clock is wrong. Set it in Reader settings."
                                             : "Could not reach the Mac. Is it on, and is this Wi-Fi working?";
    return;
  }
  if (!reply.ok()) {
    if (reply.error.empty()) reply.error = serverSays(reply);
    return;
  }
  if (request.keep == Keep::Answer) store(request.path, reply.body, time(nullptr));
}

// Returns false when the Mac was not reached.
bool Bridge::sendKept(freeink::SecureHttpClient& http, const Server& server) {
  if (keptChecked || server.token.empty()) return true;
  keptChecked = true;
  std::string text;
  {
    RenderLock lock;
    if (!Storage.exists(OUTBOX_FILE) || !Storage.readFileToString("POCKET", OUTBOX_FILE, MAX_OUTBOX, text)) return true;
  }
  bool reached = true;
  size_t sentUpTo = 0;
  while (sentUpTo < text.size()) {
    const size_t eol = text.find('\n', sentUpTo);
    if (eol == text.npos) break;
    JsonDocument doc;
    Reply reply;
    if (!deserializeJson(doc, text.data() + sentUpTo, eol - sentUpTo)) {
      // A refused change (4xx) is dropped, since repeating it cannot succeed. A pairing or server fault is kept.
      reached = exchange(http, server, doc["m"] | "", doc["p"] | "", doc["b"] | "", reply);
      if (!reached || reply.status == 401 || reply.status >= 500) break;
      if (!reply.ok()) LOG_ERR("POCKET", "Kept change refused: %d", reply.status);
    }
    sentUpTo = eol + 1;
  }
  if (!reached) keptChecked = false;
  if (!sentUpTo) return reached;
  RenderLock lock;
  std::string now;  // a change may have been added meanwhile, always at the end
  if (!Storage.readFileToString("POCKET", OUTBOX_FILE, MAX_OUTBOX, now) || now.size() < sentUpTo) return reached;
  if (now.size() == sentUpTo) {
    Storage.remove(OUTBOX_FILE);
  } else {
    writeSafely(OUTBOX_FILE, now.substr(sentUpTo));
  }
  return reached;
}

}  // namespace pocketos
