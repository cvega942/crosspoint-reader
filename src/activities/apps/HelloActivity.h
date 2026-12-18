#pragma once

#include <atomic>

#include "activities/UiListActivity.h"

class MappedInputManager;

// Minimal example app: a greeting row and a counter that goes up each time
// the counter row is tapped or confirmed. Back returns to the caller.
class HelloActivity final : public UiListActivity {
 public:
  explicit HelloActivity(GfxRenderer& renderer, MappedInputManager& mappedInput);

  void onEnter() override;

 private:
  static constexpr int ITEM_COUNT = 2;

  int listCount() const override { return ITEM_COUNT; }
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  const char* headerTitle() const override;

  // Written by the loop task, read by the render task.
  std::atomic<int> taps{0};
  char tapsText[12] = "0";
  freeink::ui::ListItem rowItems[ITEM_COUNT]{};
};
