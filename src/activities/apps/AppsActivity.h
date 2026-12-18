#pragma once

#include "activities/UiListActivity.h"

class MappedInputManager;

// Home > Apps: lists the personal apps. Each app opens on top of this list,
// so Back from an app returns here and Back from here returns Home.
class AppsActivity final : public UiListActivity {
 public:
  explicit AppsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput);

  void onEnter() override;

 private:
  enum App { APP_CALENDAR = 0, APP_HELLO, APP_COUNT };

  int listCount() const override { return APP_COUNT; }
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  void onBackButton() override;
  const char* headerTitle() const override;

  freeink::ui::ListItem rowItems[APP_COUNT]{};
};
