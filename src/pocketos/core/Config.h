#pragma once
#include <cstdint>
#include <string>

// Pairing and choices, in /.pocketos on the SD card. The token is stored in plain text: anyone holding the card can
// read it, so a lost reader has to be revoked on the Mac.
namespace pocketos {

inline constexpr const char* VERSION = "Pocket OS 0.1.10";

struct Config {
  std::string host;
  uint16_t port = 8791;
  std::string token;
  std::string away;            // the Mac's name on the internet, copied from each snapshot; empty while that is off
  bool macAllowsChat = false;  // set on the Mac, copied from each snapshot
  bool sendingOn = true;       // this reader's own switch
  bool alertsOn = true;
  bool stayOn = false;  // Home does not go to sleep, so alerts keep coming

  bool hasServer() const { return !host.empty(); }
  bool paired() const { return hasServer() && !token.empty(); }
  bool canSend() const { return macAllowsChat && sendingOn; }

  void load();
  bool save() const;
};

Config& config();

inline constexpr const char* DIR = "/.pocketos";
inline constexpr const char* CACHE_DIR = "/.pocketos/cache";
inline constexpr const char* CA_FILE = "/.pocketos/ca.pem";
inline constexpr const char* SERVER_FILE = "/.pocketos/server.json";  // written by `pocketctl card`
inline constexpr const char* CONFIG_FILE = "/.pocketos/config.json";
inline constexpr const char* TRIED_FILE = "/.pocketos/tried.txt";  // the version an update is about to start
inline constexpr const char* OUTBOX_FILE = "/.pocketos/outbox.jsonl";

// Whether `version`, as in "0.1.5", comes after the one that is running.
bool isNewer(const std::string& version);

// Removes what updates and broken-off copies leave on the SD card: Pocket OS installers older than the running version,
// and half-copied files. Nothing else is touched.
void clearLeftovers();

// Writes through a temporary file, so a power cut leaves either the old or the new version.
bool writeSafely(const char* path, const std::string& text);

}  // namespace pocketos
