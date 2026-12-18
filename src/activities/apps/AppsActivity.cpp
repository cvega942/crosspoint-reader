#include "AppsActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>

#include "HelloActivity.h"
#include "I18nKeys.h"
#include "MappedInputManager.h"
#include "activities/ActivityManager.h"
#include "calendar/CalendarActivity.h"
#include "components/UITheme.h"

namespace fui = freeink::ui;

AppsActivity::AppsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
    : UiListActivity("Apps", renderer, mappedInput) {}

const char* AppsActivity::headerTitle() const { return tr(STR_APPS); }

void AppsActivity::onEnter() {
  UiListActivity::onEnter();
  rowItems[APP_CALENDAR].label = tr(STR_CALENDAR);
  rowItems[APP_CALENDAR].actionValue = APP_CALENDAR;
  rowItems[APP_HELLO].label = tr(STR_HELLO);
  rowItems[APP_HELLO].actionValue = APP_HELLO;
}

void AppsActivity::activateIndex(const int index) {
  switch (index) {
    case APP_CALENDAR:
      if (auto activity = makeUniqueNoThrow<CalendarActivity>(renderer, mappedInput)) {
        app.clearTapFlash();
        startActivityForResult(std::move(activity), nullptr);
      } else {
        LOG_ERR("APPS", "OOM: CalendarActivity");
      }
      break;
    case APP_HELLO:
      if (auto activity = makeUniqueNoThrow<HelloActivity>(renderer, mappedInput)) {
        app.clearTapFlash();
        startActivityForResult(std::move(activity), nullptr);
      } else {
        LOG_ERR("APPS", "OOM: HelloActivity");
      }
      break;
    default:
      break;
  }
}

void AppsActivity::onBackButton() { onGoHome(HomeMenuItem::APPS); }

void AppsActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  screen.setContentMarginFromScreen(fui::Insets{static_cast<int16_t>(metrics.topPadding + metrics.headerHeight), 0,
                                                static_cast<int16_t>(metrics.buttonHintsHeight), 0});
  screen.spacer(static_cast<int16_t>(metrics.verticalSpacing));

  fui::ListProps props;
  props.items = rowItems;
  props.count = APP_COUNT;
  props.action = ACTION_ROW;
  syncListViewport(screen, props);
  screen.list(props);
}
