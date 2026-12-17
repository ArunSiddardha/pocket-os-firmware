#pragma once
#include <cstdint>
#include <memory>
#include <string>

#include "activities/Activity.h"

// Every app is one screen factory in its own file. Leave one out with -DPOCKETOS_WITHOUT_<APP>.
namespace pocketos {

using Screen = std::unique_ptr<Activity>;

Screen homeScreen(GfxRenderer&, MappedInputManager&);
Screen chatsApp(GfxRenderer&, MappedInputManager&);
Screen briefingApp(GfxRenderer&, MappedInputManager&);
Screen tasksApp(GfxRenderer&, MappedInputManager&);
Screen notesApp(GfxRenderer&, MappedInputManager&);
Screen articlesApp(GfxRenderer&, MappedInputManager&);
Screen filesApp(GfxRenderer&, MappedInputManager&);
Screen musicApp(GfxRenderer&, MappedInputManager&);
Screen prompterApp(GfxRenderer&, MappedInputManager&);
Screen jobsApp(GfxRenderer&, MappedInputManager&);
Screen settingsApp(GfxRenderer&, MappedInputManager&);

// An update the Mac offers. `id` names its file there.
struct Update {
  std::string version, id;
  uint32_t size = 0;
};
// The offer in the last answer stored for Home, if it is newer than this version.
Update storedUpdate();
Screen updateScreen(GfxRenderer&, MappedInputManager&, Update);

}  // namespace pocketos
