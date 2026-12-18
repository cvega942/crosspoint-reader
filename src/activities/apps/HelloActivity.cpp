#include "HelloActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>

#include <cstdio>

#include "I18nKeys.h"
#include "MappedInputManager.h"
#include "components/UITheme.h"

namespace fui = freeink::ui;

namespace {
enum Row { ROW_GREETING = 0, ROW_TAPS };
}  // namespace

HelloActivity::HelloActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
    : UiListActivity("Hello", renderer, mappedInput) {}

const char* HelloActivity::headerTitle() const { return tr(STR_HELLO); }

void HelloActivity::onEnter() {
  UiListActivity::onEnter();
  taps = 0;
  rowItems[ROW_GREETING].label = tr(STR_HELLO_MESSAGE);
  rowItems[ROW_GREETING].actionValue = ROW_GREETING;
  rowItems[ROW_TAPS].label = tr(STR_HELLO_TAPS);
  rowItems[ROW_TAPS].actionValue = ROW_TAPS;
}

void HelloActivity::activateIndex(const int index) {
  if (index != ROW_TAPS) return;
  ++taps;
  requestUpdate();
}

void HelloActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  screen.setContentMarginFromScreen(fui::Insets{static_cast<int16_t>(metrics.topPadding + metrics.headerHeight), 0,
                                                static_cast<int16_t>(metrics.buttonHintsHeight), 0});
  screen.spacer(static_cast<int16_t>(metrics.verticalSpacing));

  snprintf(tapsText, sizeof(tapsText), "%d", taps.load());
  rowItems[ROW_TAPS].value = tapsText;

  fui::ListProps props;
  props.items = rowItems;
  props.count = ITEM_COUNT;
  props.action = ACTION_ROW;
  props.valueInset = 8;
  syncListViewport(screen, props);
  screen.list(props);
}
