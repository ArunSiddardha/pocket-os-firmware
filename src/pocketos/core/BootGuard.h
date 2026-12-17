#pragma once

// Keeps a way back to the firmware in the other app slot: CrossPoint at first, the previous Pocket OS after an update.
//
// A fresh install starts as "pending": the bootloader returns to the previous firmware after any reset until
// confirm() runs. After that, three crashes in a row, each within minutes of the start, hand over to the other slot.
namespace pocketos::bootguard {

// First thing in setup(): counts failed starts and arms the start-up timer.
void begin();

// setup() stopped early because the SD card is missing. That is not a firmware fault, so it is neither counted nor
// confirmed.
void cardMissing();

// Every loop() pass. Confirms the start once the screen has painted and the loop has run for a few seconds.
void tick();

// Sleep resets the chip, which would roll back a pending install that is in fact working.
void beforeSleep();

// Whether this start has proved itself.
bool settled();

// What the other slot holds. The first call reads the whole slot (about 2 seconds), later ones remember.
enum class Other { Nothing, CrossPoint, PocketOs };
Other other();

// Writing to the other slot is refused while CrossPoint is in it, unless install() was told to.
bool mayReplaceOther();

// Checks the image on the SD card, writes it to the other slot and restarts into it. The user must have agreed to lose
// what is there. Returns only on failure, with the reason. The running firmware is not touched either way.
const char* install(const char* path, void (*progress)(int percent, void* ctx), void* ctx);

// Restarts into the other slot. Returns only if that slot has no valid firmware.
bool switchToOther();

}  // namespace pocketos::bootguard
