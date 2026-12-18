#pragma once

// Calendar logic with no Arduino dependencies, so it can be tested on a host:
// civil-date math, a streaming iCalendar (.ics) parser, a compact SD cache
// line format, and month expansion of single and recurring events.
//
// Dates are "day numbers": days since 1970-01-01. Times are minutes after
// local midnight; -1 means all-day. UTC times in the feed are converted to
// device-local time with localtime_r (TZ comes from the clock settings).
// TZID times are taken as local wall time, which is right when the calendar
// and the device share a timezone.

#include <cstddef>
#include <cstdint>

namespace cal {

int32_t daysFromCivil(int year, int month, int day);
void civilFromDays(int32_t days, int& year, int& month, int& day);
int weekday(int32_t days);  // 0 = Sunday
int daysInMonth(int year, int month);

constexpr int MAX_EXDATES = 24;
constexpr size_t SUMMARY_LEN = 96;
constexpr size_t RRULE_LEN = 160;

struct Event {
  uint32_t uidHash = 0;
  int32_t startDay = 0;
  int16_t startMin = -1;
  int32_t endDay = 0;  // inclusive
  bool hasStart = false;
  bool cancelled = false;
  bool isOverride = false;  // has RECURRENCE-ID: replaces one occurrence of uidHash
  int32_t recurrenceDay = 0;
  int exdateCount = 0;
  int32_t exdates[MAX_EXDATES] = {};
  char summary[SUMMARY_LEN] = {};
  char rrule[RRULE_LEN] = {};
};

// Feed the response body in any chunk sizes; onEvent runs at each END:VEVENT.
class IcsParser {
 public:
  using EventSink = void (*)(const Event& event, void* user);
  IcsParser(EventSink sink, void* user) : sink(sink), user(user) {}
  void feed(const char* data, size_t len);
  void finish();
  int eventCount() const { return events; }

 private:
  static constexpr size_t LINE_LEN = 512;
  void processLine();
  void handleProperty(const char* name, const char* params, const char* value);

  EventSink sink;
  void* user;
  char line[LINE_LEN] = {};
  size_t lineLen = 0;
  bool lineDone = false;  // saw end of a physical line; next char decides folding
  bool inEvent = false;
  int subDepth = 0;  // VALARM etc. inside a VEVENT
  int events = 0;
  Event current;
};

// Cache file: one record per line.
//   E <uid> <startDay> <startMin> <endDay> <rrule|-> <exdates|-> <summary>
//   X <uid> <recurrenceDay>        (an override replaced this occurrence)
// Returns the line length written (0 if it did not fit).
size_t formatCacheLine(const Event& event, char* out, size_t outLen);

struct CacheRecord {
  bool isException = false;
  uint32_t uidHash = 0;
  int32_t startDay = 0;
  int16_t startMin = -1;
  int32_t endDay = 0;
  int32_t exceptionDay = 0;
  int exdateCount = 0;
  int32_t exdates[MAX_EXDATES] = {};
  const char* rrule = nullptr;    // points into the parsed line; empty when none
  const char* summary = nullptr;  // points into the parsed line
};
// Parses in place (replaces tabs with NULs). False for malformed lines.
bool parseCacheLine(char* line, CacheRecord& out);

// Keep-in-cache window check, so old one-off events don't fill the SD file.
bool worthCaching(const Event& event, int32_t today);

// One event shown in a month.
struct Occurrence {
  uint8_t day = 0;  // 1..31
  int16_t startMin = -1;
  char title[64] = {};
};

struct Exception {
  uint32_t uidHash;
  int32_t day;
};

class MonthEvents {
 public:
  static constexpr int MAX_OCCURRENCES = 160;
  static constexpr int MAX_EXCEPTIONS = 64;

  void begin(int year, int month);
  // Pass every X record before the E records (two passes over the cache).
  void addException(const CacheRecord& record);
  void addEvent(const CacheRecord& record);
  void sort();

  int year = 0;
  int month = 0;
  int count = 0;
  bool truncated = false;
  uint8_t perDay[32] = {};
  Occurrence items[MAX_OCCURRENCES];

 private:
  bool isExcluded(const CacheRecord& record, int32_t occurrenceStart) const;
  void emit(const CacheRecord& record, int32_t day);

  int32_t firstDay = 0;
  int32_t lastDay = 0;
  int exceptionCount = 0;
  Exception exceptions[MAX_EXCEPTIONS] = {};
};

// Occurrence start days of a record that touch [rangeStart, rangeEnd],
// before EXDATE filtering. Returns false when the RRULE was not understood
// (the caller then shows only the first occurrence).
using DayCallback = void (*)(int32_t occurrenceStart, void* user);
bool expandRecurrence(const char* rrule, int32_t start, int32_t span, int32_t rangeStart, int32_t rangeEnd,
                      DayCallback callback, void* user);

}  // namespace cal
