#pragma once
#include "PagedText.h"

namespace pocketos {

// Asks before something is sent or removed, and shows the whole text. The result is cancelled unless `yes` is tapped.
class Confirm final : public PagedText {
  std::string body, no, yes;

 public:
  Confirm(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string heading, std::string body, std::string no,
          std::string yes)
      : PagedText("PocketConfirm", std::move(heading), renderer, mappedInput),
        body(std::move(body)),
        no(std::move(no)),
        yes(std::move(yes)) {}

  void onEnter() override {
    PagedText::onEnter();
    answer(false);
    setContent({{"", body}});
    setActions({no, yes});
  }

 protected:
  void onAction(const int index) override {
    answer(index == 1);
    finish();
  }

 private:
  void answer(const bool ok) {
    ActivityResult result;
    result.isCancelled = !ok;
    setResult(std::move(result));
  }
};

}  // namespace pocketos
