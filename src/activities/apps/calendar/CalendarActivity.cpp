#include "CalendarActivity.h"

#include <GfxRenderer.h>
#include <HalClock.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>
#include <WiFi.h>

#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "CrossPointSettings.h"
#include "I18nKeys.h"
#include "MappedInputManager.h"
#include "activities/network/WifiSelectionActivity.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "network/HttpDownloader.h"

namespace {

// English names: this is a personal app and the cache stores only numbers.
constexpr const char* MONTHS[] = {"January", "February", "March",     "April",   "May",      "June",
                                  "July",    "August",   "September", "October", "November", "December"};
constexpr const char* MONTHS_SHORT[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
constexpr const char* WEEKDAYS[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
constexpr const char* WEEKDAY_LETTERS[] = {"S", "M", "T", "W", "T", "F", "S"};

constexpr int MAX_URLS = 4;
constexpr size_t CONFIG_CAP = 4096;

constexpr const char* CONFIG_TEMPLATE =
    "# Calendar app: put one iCal (.ics) address per line.\n"
    "# Google Calendar on a computer: Settings > (your calendar) > Integrate calendar >\n"
    "# \"Public address in iCal format\" (or \"Secret address in iCal format\").\n"
    "# Lines starting with # are ignored. Then press Sync in the Calendar app.\n";

// Buffered line reader over a HalFile: the cache can hold thousands of lines.
class LineReader {
 public:
  explicit LineReader(HalFile& file) : file(file) {}
  bool next(char* out, const size_t cap) {
    size_t n = 0;
    bool any = false;
    while (true) {
      if (pos >= len) {
        len = file.read(buf, sizeof(buf));
        pos = 0;
        if (len <= 0) {
          out[n] = '\0';
          return any;
        }
      }
      const char c = buf[pos++];
      any = true;
      if (c == '\n') break;
      if (n + 1 < cap) out[n++] = c;
    }
    out[n] = '\0';
    return true;
  }

 private:
  HalFile& file;
  char buf[512];
  int len = 0;
  int pos = 0;
};

struct SyncContext {
  HalFile file;
  int32_t today = INT32_MIN;
  int written = 0;
  bool writeOk = true;
  char line[640];
};

void writeEvent(const cal::Event& event, void* user) {
  auto& ctx = *static_cast<SyncContext*>(user);
  if (!ctx.writeOk || !cal::worthCaching(event, ctx.today)) return;
  const size_t n = cal::formatCacheLine(event, ctx.line, sizeof(ctx.line));
  if (n == 0) return;
  if (ctx.file.write(ctx.line, n) != n) {
    ctx.writeOk = false;
    return;
  }
  ++ctx.written;
}

void formatMinutes(const int minutes, char* out, const size_t len) {
  const int h = minutes / 60;
  const int m = minutes % 60;
  if (SETTINGS.clockFormat == 1) {
    snprintf(out, len, "%d:%02d %s", h % 12 == 0 ? 12 : h % 12, m, h < 12 ? "AM" : "PM");
  } else {
    snprintf(out, len, "%02d:%02d", h, m);
  }
}

}  // namespace

void CalendarActivity::onEnter() {
  Activity::onEnter();
  month = makeUniqueNoThrow<cal::MonthEvents>();
  if (!month) {
    LOG_ERR("CAL", "OOM: MonthEvents (%u bytes)", static_cast<unsigned>(sizeof(cal::MonthEvents)));
    finish();
    return;
  }
  Storage.ensureDirectoryExists(DIR_PATH);
  if (!Storage.exists(CONFIG_PATH)) Storage.writeFile(CONFIG_PATH, String(CONFIG_TEMPLATE));

  readToday();
  if (todayKnown) {
    showMonth(todayYear, todayMonth, todayDay);
  } else {
    showMonth(viewYear, viewMonth, 1);
    if (lastSync > 0) {
      struct tm t;
      localtime_r(&lastSync, &t);
      showMonth(t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
    }
    setStatus(tr(STR_CAL_CLOCK_NOT_SET));
  }
  requestUpdate();
}

void CalendarActivity::onExit() {
  Activity::onExit();
  turnWifiOffIfOwned();
  month.reset();
}

void CalendarActivity::readToday() {
  struct tm t;
  bool ok = halClock.localTime(t) && t.tm_year + 1900 >= 2024;
  if (!ok) {
    const time_t now = time(nullptr);
    if (now > 1700000000) {
      localtime_r(&now, &t);
      ok = true;
    }
  }
  todayKnown = ok;
  if (ok) {
    todayYear = t.tm_year + 1900;
    todayMonth = t.tm_mon + 1;
    todayDay = t.tm_mday;
  }
}

void CalendarActivity::showMonth(const int year, const int monthNumber, const int day) {
  viewYear = year;
  viewMonth = monthNumber;
  selectedDay = std::max(1, std::min(day, cal::daysInMonth(year, monthNumber)));
  loadMonth();
}

void CalendarActivity::loadMonth() {
  if (!month) return;
  RenderLock lock;
  month->begin(viewYear, viewMonth);
  HalFile file;
  if (!Storage.exists(CACHE_PATH) || !Storage.openFileForRead("CAL", CACHE_PATH, file)) return;
  char line[640];
  // Pass 0 collects overrides (X lines) so pass 1 can drop the occurrences they replace.
  for (int pass = 0; pass < 2; ++pass) {
    file.seekSet(0);
    LineReader reader(file);
    while (reader.next(line, sizeof(line))) {
      if (line[0] == '#') {
        if (pass == 0) lastSync = static_cast<time_t>(strtoll(line + 2, nullptr, 10));
        continue;
      }
      cal::CacheRecord record;
      if (!cal::parseCacheLine(line, record)) continue;
      if (pass == 0 && record.isException) month->addException(record);
      if (pass == 1 && !record.isException) month->addEvent(record);
    }
  }
  file.close();
  month->sort();
}

void CalendarActivity::moveSelection(const int deltaDays) {
  int y, m, d;
  cal::civilFromDays(cal::daysFromCivil(viewYear, viewMonth, selectedDay) + deltaDays, y, m, d);
  if (y != viewYear || m != viewMonth) {
    showMonth(y, m, d);
  } else {
    selectedDay = d;
  }
  requestUpdate();
}

void CalendarActivity::setStatus(const char* text) { snprintf(status, sizeof(status), "%s", text ? text : ""); }

CalendarActivity::Layout CalendarActivity::computeLayout() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int width = renderer.getScreenWidth();
  const int height = renderer.getScreenHeight();
  Layout l{};
  const int top = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing;
  l.gridY = top + renderer.getLineHeight(SMALL_FONT_ID) + 8;
  l.cellW = (width - 2 * metrics.contentSidePadding) / 7;
  l.gridX = (width - 7 * l.cellW) / 2;
  l.firstWeekday = cal::weekday(cal::daysFromCivil(viewYear, viewMonth, 1));
  l.weeks = (l.firstWeekday + cal::daysInMonth(viewYear, viewMonth) + 6) / 7;
  const int available = height - l.gridY - metrics.buttonHintsHeight;
  l.cellH = std::min(l.cellW, available * 55 / 100 / l.weeks);
  l.listY = l.gridY + l.weeks * l.cellH + metrics.verticalSpacing + 4;
  return l;
}

void CalendarActivity::loop() {
  if (state == State::SYNCING) {
    requestUpdateAndWait();  // show "Syncing" before the blocking download
    runSync();
    return;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Back) || mappedInput.wasBackGesture()) {
    finish();
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    startSync();
    return;
  }
  if (mappedInput.wasPressed(MappedInputManager::Button::Left)) return moveSelection(-1);
  if (mappedInput.wasPressed(MappedInputManager::Button::Right)) return moveSelection(1);
  if (mappedInput.wasPressed(MappedInputManager::Button::Up)) return moveSelection(-7);
  if (mappedInput.wasPressed(MappedInputManager::Button::Down)) return moveSelection(7);

  const auto swipe = mappedInput.wasSwipe();
  if (swipe == MappedInputManager::SwipeDir::Left || swipe == MappedInputManager::SwipeDir::Right) {
    const int delta = swipe == MappedInputManager::SwipeDir::Left ? 1 : -1;
    const int index = viewYear * 12 + (viewMonth - 1) + delta;
    showMonth(index / 12, index % 12 + 1, selectedDay);
    requestUpdate();
    return;
  }

  int x = 0;
  int y = 0;
  if (mappedInput.wasScreenTapped(x, y)) {
    const Layout l = computeLayout();
    if (x < l.gridX || y < l.gridY) return;
    const int col = (x - l.gridX) / l.cellW;
    const int row = (y - l.gridY) / l.cellH;
    if (col >= 7 || row >= l.weeks) return;
    const int day = row * 7 + col - l.firstWeekday + 1;
    if (day >= 1 && day <= cal::daysInMonth(viewYear, viewMonth)) {
      selectedDay = day;
      requestUpdate();
    }
  }
}

void CalendarActivity::startSync() {
  setStatus(nullptr);
  if (WiFi.status() == WL_CONNECTED) {
    state = State::SYNCING;
    requestUpdate();
    return;
  }
  auto wifi = makeUniqueNoThrow<WifiSelectionActivity>(renderer, mappedInput);
  if (!wifi) {
    LOG_ERR("CAL", "OOM: WifiSelectionActivity");
    return;
  }
  wifiOwned = true;
  startActivityForResult(std::move(wifi), [this](const ActivityResult& result) {
    if (result.isCancelled) {
      turnWifiOffIfOwned();
      setStatus(tr(STR_CAL_SYNC_CANCELLED));
    } else {
      state = State::SYNCING;
    }
    requestUpdate();
  });
}

void CalendarActivity::turnWifiOffIfOwned() {
  if (!wifiOwned) return;
  wifiOwned = false;
  if (WiFi.getMode() != WIFI_MODE_NULL) {
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
  }
}

void CalendarActivity::runSync() {
  state = State::VIEW;

  std::string config;
  Storage.readFileToString("CAL", CONFIG_PATH, CONFIG_CAP, config);
  std::vector<std::string> urls;
  size_t pos = 0;
  while (pos < config.size() && static_cast<int>(urls.size()) < MAX_URLS) {
    size_t end = config.find('\n', pos);
    if (end == std::string::npos) end = config.size();
    std::string entry = config.substr(pos, end - pos);
    pos = end + 1;
    const size_t first = entry.find_first_not_of(" \t\r");
    if (first == std::string::npos || entry[first] == '#') continue;
    entry = entry.substr(first, entry.find_last_not_of(" \t\r") - first + 1);
    if (entry.rfind("webcal://", 0) == 0) entry = "https://" + entry.substr(9);
    if (entry.rfind("http://", 0) == 0 || entry.rfind("https://", 0) == 0) urls.push_back(std::move(entry));
  }
  if (urls.empty()) {
    setStatus(tr(STR_CAL_NO_URL));
    turnWifiOffIfOwned();
    requestUpdate();
    return;
  }

  if (halClock.syncFromNTP()) {
    SETTINGS.clockHasBeenSynced = 1;
    SETTINGS.saveToFile();
  }
  readToday();

  // Heap, not the loop task's stack: ~1.3 KB of line and event buffers.
  auto ctx = makeUniqueNoThrow<SyncContext>();
  std::unique_ptr<cal::IcsParser> parser;
  if (ctx) parser = makeUniqueNoThrow<cal::IcsParser>(writeEvent, ctx.get());
  if (!ctx || !parser) {
    LOG_ERR("CAL", "OOM: sync buffers");
    setStatus(tr(STR_CAL_SYNC_FAILED));
    turnWifiOffIfOwned();
    requestUpdate();
    return;
  }
  ctx->today = todayKnown ? cal::daysFromCivil(todayYear, todayMonth, todayDay) : INT32_MIN;

  Storage.remove(TEMP_PATH);
  bool ok = Storage.openFileForWrite("CAL", TEMP_PATH, ctx->file);
  int httpStatus = 0;
  if (ok) {
    char header[32];
    const int n = snprintf(header, sizeof(header), "#\t%lld\n", static_cast<long long>(time(nullptr)));
    ok = ctx->file.write(header, n) == static_cast<size_t>(n);
  }
  for (size_t i = 0; ok && i < urls.size(); ++i) {
    *parser = cal::IcsParser(writeEvent, ctx.get());
    ok = HttpDownloader::fetchUrl(urls[i], [&](const uint8_t* data, const size_t len) {
      parser->feed(reinterpret_cast<const char*>(data), len);
      return ctx->writeOk;
    });
    parser->finish();
    ok = ok && ctx->writeOk;
    if (!ok) {
      httpStatus = HttpDownloader::lastStatus();
      LOG_ERR("CAL", "Fetch %u failed, HTTP %d", static_cast<unsigned>(i + 1), httpStatus);
    }
  }
  ctx->file.close();
  turnWifiOffIfOwned();

  if (ok && Storage.replaceFile(TEMP_PATH, CACHE_PATH)) {
    snprintf(status, sizeof(status), "%s %d", tr(STR_CAL_SYNCED), ctx->written);
    LOG_INF("CAL", "Synced %d events from %u calendars", ctx->written, static_cast<unsigned>(urls.size()));
  } else {
    Storage.remove(TEMP_PATH);
    if (httpStatus > 0) {
      snprintf(status, sizeof(status), "%s (HTTP %d)", tr(STR_CAL_SYNC_FAILED), httpStatus);
    } else {
      setStatus(tr(STR_CAL_SYNC_FAILED));
    }
  }

  if (todayKnown) {
    showMonth(todayYear, todayMonth, todayDay);
  } else {
    loadMonth();
  }
  requestUpdate();
}

void CalendarActivity::render(RenderLock&&) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int width = renderer.getScreenWidth();
  const int height = renderer.getScreenHeight();
  renderer.clearScreen();

  char title[32];
  snprintf(title, sizeof(title), "%s %d", MONTHS[viewMonth - 1], viewYear);
  char synced[24] = {};
  if (lastSync > 0) {
    struct tm t;
    localtime_r(&lastSync, &t);
    snprintf(synced, sizeof(synced), "%d %s %02d:%02d", t.tm_mday, MONTHS_SHORT[t.tm_mon], t.tm_hour, t.tm_min);
  }
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, width, metrics.headerHeight}, title,
                 synced[0] ? synced : nullptr);

  if (state == State::SYNCING) {
    renderer.drawCenteredText(UI_12_FONT_ID, height / 2, tr(STR_CAL_SYNCING), true, EpdFontFamily::BOLD);
    renderer.displayBuffer();
    return;
  }

  const Layout l = computeLayout();
  const int dim = cal::daysInMonth(viewYear, viewMonth);

  // Weekday letters.
  const int letterY = l.gridY - renderer.getLineHeight(SMALL_FONT_ID) - 4;
  for (int c = 0; c < 7; ++c) {
    const int w = renderer.getTextWidth(SMALL_FONT_ID, WEEKDAY_LETTERS[c]);
    renderer.drawText(SMALL_FONT_ID, l.gridX + c * l.cellW + (l.cellW - w) / 2, letterY, WEEKDAY_LETTERS[c]);
  }

  // Grid lines.
  const int gridRight = l.gridX + 7 * l.cellW;
  const int gridBottom = l.gridY + l.weeks * l.cellH;
  for (int r = 0; r <= l.weeks; ++r) renderer.drawLine(l.gridX, l.gridY + r * l.cellH, gridRight, l.gridY + r * l.cellH);
  for (int c = 0; c <= 7; ++c) renderer.drawLine(l.gridX + c * l.cellW, l.gridY, l.gridX + c * l.cellW, gridBottom);

  // Day cells: today is filled black, the selection gets a thick frame, dots count events (max 3).
  for (int day = 1; day <= dim; ++day) {
    const int index = l.firstWeekday + day - 1;
    const int cx = l.gridX + (index % 7) * l.cellW;
    const int cy = l.gridY + (index / 7) * l.cellH;
    const bool isToday = todayKnown && todayYear == viewYear && todayMonth == viewMonth && todayDay == day;
    if (isToday) renderer.fillRect(cx + 1, cy + 1, l.cellW - 1, l.cellH - 1, true);
    char number[4];
    snprintf(number, sizeof(number), "%d", day);
    renderer.drawText(UI_10_FONT_ID, cx + 6, cy + 4, number, !isToday);
    if (day == selectedDay) renderer.drawRect(cx + 3, cy + 3, l.cellW - 6, l.cellH - 6, 3, !isToday);
    const int dots = month ? std::min<int>(month->perDay[day], 3) : 0;
    const int dotsWidth = dots * 9 - 3;
    for (int i = 0; i < dots; ++i) {
      renderer.fillRect(cx + (l.cellW - dotsWidth) / 2 + i * 9, cy + l.cellH - 13, 6, 6, !isToday);
    }
  }

  // Selected day's events.
  const int side = metrics.contentSidePadding;
  int y = l.listY;
  char heading[48];
  snprintf(heading, sizeof(heading), "%s, %s %d", WEEKDAYS[cal::weekday(cal::daysFromCivil(viewYear, viewMonth, selectedDay))],
           MONTHS[viewMonth - 1], selectedDay);
  renderer.drawText(UI_12_FONT_ID, side, y, heading, true, EpdFontFamily::BOLD);
  y += renderer.getLineHeight(UI_12_FONT_ID) + 8;

  const int lineH = renderer.getLineHeight(UI_10_FONT_ID) + 6;
  const int bottom = height - metrics.buttonHintsHeight - (status[0] ? lineH : 0) - 4;
  const int timeW = std::max(renderer.getTextWidth(UI_10_FONT_ID, tr(STR_CAL_ALL_DAY)),
                             renderer.getTextWidth(UI_10_FONT_ID, "12:00 PM")) +
                    14;
  int total = 0;
  if (month) {
    for (int i = 0; i < month->count; ++i) total += month->items[i].day == selectedDay;
  }
  int shown = 0;
  for (int i = 0; month && i < month->count; ++i) {
    const auto& item = month->items[i];
    if (item.day != selectedDay) continue;
    const bool lastFits = y + lineH <= bottom;
    const bool needMoreLine = shown < total - 1 && y + 2 * lineH > bottom;
    if (!lastFits || needMoreLine) {
      char more[32];
      snprintf(more, sizeof(more), "+%d %s", total - shown, tr(STR_CAL_MORE));
      if (y + lineH <= bottom) renderer.drawText(UI_10_FONT_ID, side, y, more);
      break;
    }
    char timeText[16];
    if (item.startMin < 0) {
      snprintf(timeText, sizeof(timeText), "%s", tr(STR_CAL_ALL_DAY));
    } else {
      formatMinutes(item.startMin, timeText, sizeof(timeText));
    }
    renderer.drawText(UI_10_FONT_ID, side, y, timeText);
    const std::string titleText = renderer.truncatedText(UI_10_FONT_ID, item.title, width - 2 * side - timeW);
    renderer.drawText(UI_10_FONT_ID, side + timeW, y, titleText.c_str(), true, EpdFontFamily::BOLD);
    y += lineH;
    ++shown;
  }
  if (total == 0) renderer.drawText(UI_10_FONT_ID, side, y, tr(STR_CAL_NO_EVENTS));

  if (status[0]) {
    renderer.drawCenteredText(SMALL_FONT_ID, height - metrics.buttonHintsHeight - lineH, status);
  }

  const auto labels =
      mappedInput.mapLabels(tr(STR_BACK), tr(STR_CAL_SYNC), tr(STR_DIR_LEFT), tr(STR_DIR_RIGHT));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  renderer.displayBuffer();
}
