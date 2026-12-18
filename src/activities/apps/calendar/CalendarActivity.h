#pragma once

#include <ctime>
#include <memory>

#include "CalendarCore.h"
#include "activities/Activity.h"

// Month calendar fed by one or more iCalendar (.ics) URLs, e.g. a Google
// Calendar "Public address in iCal format". URLs live in CONFIG_PATH, one per
// line. Sync (Confirm) downloads them over Wi-Fi into a compact cache on the
// SD card; the month view reads only that cache, so Wi-Fi stays off otherwise.
class CalendarActivity final : public Activity {
 public:
  explicit CalendarActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("Calendar", renderer, mappedInput) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;

  static constexpr const char* DIR_PATH = "/apps/calendar";
  static constexpr const char* CONFIG_PATH = "/apps/calendar/calendars.txt";
  static constexpr const char* CACHE_PATH = "/apps/calendar/events.tsv";
  static constexpr const char* TEMP_PATH = "/apps/calendar/events.tmp";

 private:
  enum class State { VIEW, SYNCING };

  struct Layout {
    int gridX;
    int gridY;
    int cellW;
    int cellH;
    int weeks;
    int firstWeekday;  // column of day 1
    int listY;
  };

  Layout computeLayout() const;
  void readToday();
  void loadMonth();
  void showMonth(int year, int month, int day);
  void moveSelection(int deltaDays);
  void startSync();
  void runSync();
  void turnWifiOffIfOwned();
  void setStatus(const char* text);

  std::unique_ptr<cal::MonthEvents> month;
  State state = State::VIEW;
  bool wifiOwned = false;
  bool todayKnown = false;
  int todayYear = 2026, todayMonth = 1, todayDay = 1;
  int viewYear = 2026, viewMonth = 1;
  int selectedDay = 1;
  time_t lastSync = 0;
  char status[96] = {};
};
