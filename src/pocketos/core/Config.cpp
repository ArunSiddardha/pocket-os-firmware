#include "Config.h"

#include <ArduinoJson.h>
#include <HalStorage.h>
#include <Logging.h>

#include <algorithm>
#include <cstdio>
#include <vector>

namespace pocketos {

Config& config() {
  static Config instance;
  return instance;
}

bool isNewer(const std::string& version) {
  int a[3] = {}, b[3] = {};
  if (sscanf(version.c_str(), "%d.%d.%d", &a[0], &a[1], &a[2]) != 3) return false;
  if (sscanf(VERSION, "Pocket OS %d.%d.%d", &b[0], &b[1], &b[2]) != 3) return false;
  return std::lexicographical_compare(b, b + 3, a, a + 3);
}

void clearLeftovers() {
  for (const std::string folder : {"/", "/Books/From Mac/"}) {
    std::vector<std::string> old;
    {
      HalFile dir = Storage.open(folder.c_str());
      if (!dir || !dir.isDirectory()) continue;
      for (HalFile entry = dir.openNextFile(); entry; entry = dir.openNextFile()) {
        char name[160] = {};
        if (entry.isDirectory() || !entry.getName(name, sizeof(name))) continue;
        const std::string text = name;
        int a = 0, b = 0, c = 0, end = 0;
        if (sscanf(name, "Pocket OS %d.%d.%d.bin%n", &a, &b, &c, &end) == 3 && end == static_cast<int>(text.size())) {
          const std::string version = std::to_string(a) + "." + std::to_string(b) + "." + std::to_string(c);
          if (!isNewer(version) && "Pocket OS " + version != VERSION) old.push_back(folder + text);
        } else if (folder != "/" && text.ends_with(".part")) {
          old.push_back(folder + text);
        }
      }
    }
    for (const auto& path : old) {
      LOG_INF("POCKET", "Removed %s: %d", path.c_str(), static_cast<int>(Storage.remove(path.c_str())));
    }
  }
}

bool writeSafely(const char* path, const std::string& text) {
  const std::string tmp = std::string(path) + ".tmp";
  {
    HalFile file;
    if (!Storage.openFileForWrite("POCKET", tmp, file)) return false;
    const bool ok = file.write(text.data(), text.size()) == text.size();
    file.close();
    if (!ok) return false;
  }
  return Storage.replaceFile(tmp.c_str(), path);
}

void Config::load() {
  *this = Config{};
  std::string text;
  JsonDocument doc;
  if (Storage.exists(CONFIG_FILE) && Storage.readFileToString("POCKET", CONFIG_FILE, 4096, text) &&
      !deserializeJson(doc, text)) {
    host = doc["host"] | "";
    port = doc["port"] | 8791;
    token = doc["token"] | "";
    away = doc["away"] | "";
    macAllowsChat = doc["mac_allows_chat"] | false;
    sendingOn = doc["sending_on"] | true;
    alertsOn = doc["alerts_on"] | true;
    stayOn = doc["stay_on"] | false;
  }
  if (!paired() && Storage.exists(SERVER_FILE) && Storage.readFileToString("POCKET", SERVER_FILE, 1024, text) &&
      !deserializeJson(doc, text)) {
    host = doc["host"] | "";
    port = doc["port"] | 8791;
  }
}

bool Config::save() const {
  JsonDocument doc;
  doc["host"] = host;
  doc["port"] = port;
  doc["token"] = token;
  doc["away"] = away;
  doc["mac_allows_chat"] = macAllowsChat;
  doc["sending_on"] = sendingOn;
  doc["alerts_on"] = alertsOn;
  doc["stay_on"] = stayOn;
  std::string text;
  serializeJson(doc, text);
  return Storage.ensureDirectoryExists(DIR) && writeSafely(CONFIG_FILE, text);
}

}  // namespace pocketos
