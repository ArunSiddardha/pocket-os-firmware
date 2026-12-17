#pragma once
#include <string>

#include "activities/Activity.h"

// News from the Mac, shown as a strip over whatever Pocket OS screen is open. The reader asks while it is awake: asleep
// it has no Wi-Fi and only its power button wakes it. What happened meanwhile comes with the first answer.
namespace pocketos::alerts {

// Every pass of the main loop, with the name of the open screen. Returns a screen to put on top, or nothing.
std::unique_ptr<Activity> tick(const std::string& screen, GfxRenderer& renderer, MappedInputManager& mappedInput);

// True once after news came, so Home gets fresh numbers.
bool takeNews();

}  // namespace pocketos::alerts
