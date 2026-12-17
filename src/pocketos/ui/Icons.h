#pragma once
#include <GfxRenderer.h>

#include "IconData.h"

namespace pocketos {

inline constexpr int ICON_PX = 48;

// Draws in runs, so it is right in every orientation.
inline void drawIcon48(GfxRenderer& renderer, const uint8_t* bits, const int x, const int y) {
  for (int row = 0; row < ICON_PX; row++) {
    int start = -1;
    for (int col = 0; col <= ICON_PX; col++) {
      const bool ink = col < ICON_PX && (bits[row * ICON_PX / 8 + col / 8] >> (7 - col % 8) & 1);
      if (ink && start < 0) start = col;
      if (!ink && start >= 0) {
        renderer.fillRect(x + start, y + row, col - start, 1);
        start = -1;
      }
    }
  }
}

}  // namespace pocketos
