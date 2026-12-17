#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

// Full check of an ESP32-S3 app image through a reader callback, so it runs on a flash partition and in host tests.
// Sha needs begin(), add(data, len) and finish(out[32]).
namespace pocketos {

// In every Pocket OS image from 0.1.4 on, because this check is compiled into it.
inline constexpr std::string_view POCKETOS_TAG = "FEYNIX-POCKETOS-IMAGE-V1;";

struct ImageInfo {
  bool valid = false;
  bool crosspointX4Pro = false;  // carries CrossPoint's board tag, as Pocket OS does too
  bool pocketOs = false;
  size_t size = 0;
};

template <typename Read, typename Sha>
ImageInfo checkImage(const size_t limit, Read read, Sha& sha, uint8_t* buf, const size_t bufSize) {
  static constexpr std::string_view TAG = "CROSSPOINT-BOARD-V1:x4pro;";
  static constexpr uint16_t CHIP_ESP32S3 = 9;
  ImageInfo info;
  uint8_t head[24];
  if (bufSize <= std::max(TAG.size(), POCKETOS_TAG.size()) || limit < sizeof(head) || !read(size_t{0}, head, sizeof(head))) return info;
  const uint8_t segments = head[1];
  if (head[0] != 0xE9 || segments == 0 || segments > 16 || (head[12] | head[13] << 8) != CHIP_ESP32S3 || head[23] != 1)
    return info;
  sha.begin();
  sha.add(head, sizeof(head));

  size_t pos = sizeof(head);
  uint8_t checksum = 0xEF;
  static constexpr size_t LONGEST = std::max(TAG.size(), POCKETOS_TAG.size());
  char carry[LONGEST * 2];
  size_t carried = 0;
  const auto scan = [&](const uint8_t* data, const size_t len) {
    if (info.crosspointX4Pro && info.pocketOs) return;
    const std::string_view view(reinterpret_cast<const char*>(data), len);
    // The tag may straddle two reads: join the last bytes of the previous one with the start of this one.
    const size_t take = std::min(len, LONGEST - 1);
    memcpy(carry + carried, data, take);
    const std::string_view joined(carry, carried + take);
    const auto has = [&](const std::string_view tag) { return view.find(tag) != view.npos || joined.find(tag) != view.npos; };
    info.crosspointX4Pro |= has(TAG);
    info.pocketOs |= has(POCKETOS_TAG);
    // A read shorter than a tag must not drop what came before it.
    const size_t keep = std::min(carried + take, LONGEST - 1);
    if (len < LONGEST - 1) {
      memmove(carry, carry + carried + take - keep, keep);
      carried = keep;
    } else {
      memcpy(carry, data + len - take, take);
      carried = take;
    }
  };

  for (int s = 0; s < segments; s++) {
    uint8_t sh[8];
    if (limit - pos < sizeof(sh) || !read(pos, sh, sizeof(sh))) return info;
    sha.add(sh, sizeof(sh));
    pos += sizeof(sh);
    uint32_t len;
    memcpy(&len, sh + 4, sizeof(len));
    if (len > limit - pos) return info;
    while (len) {
      const size_t n = std::min<size_t>(len, bufSize);
      if (!read(pos, buf, n)) return info;
      sha.add(buf, n);
      for (size_t i = 0; i < n; i++) checksum ^= buf[i];
      scan(buf, n);
      pos += n;
      len -= n;
    }
  }
  // Zero padding up to the last byte of a 16-byte block, which holds the checksum; then SHA-256 of all of it.
  const size_t pad = 16 - pos % 16;
  uint8_t tail[16 + 32];
  if (limit - pos < pad + 32 || !read(pos, tail, pad + 32)) return info;
  sha.add(tail, pad);
  uint8_t digest[32];
  sha.finish(digest);
  info.size = pos + pad + 32;
  info.valid = tail[pad - 1] == checksum && memcmp(digest, tail + pad, 32) == 0;
  return info;
}

}  // namespace pocketos
