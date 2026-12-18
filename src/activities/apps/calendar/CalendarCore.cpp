#include "CalendarCore.h"

#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

namespace cal {

// --- civil dates (Howard Hinnant's algorithms) --------------------------------

int32_t daysFromCivil(int year, const int month, const int day) {
  year -= month <= 2;
  const int era = (year >= 0 ? year : year - 399) / 400;
  const int yoe = year - era * 400;
  const int doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
  const int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}

void civilFromDays(int32_t days, int& year, int& month, int& day) {
  days += 719468;
  const int era = (days >= 0 ? days : days - 146096) / 146097;
  const int doe = days - era * 146097;
  const int yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const int doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const int mp = (5 * doy + 2) / 153;
  day = doy - (153 * mp + 2) / 5 + 1;
  month = mp + (mp < 10 ? 3 : -9);
  year = yoe + era * 400 + (month <= 2);
}

int weekday(const int32_t days) { return static_cast<int>(((days % 7) + 7 + 4) % 7); }

int daysInMonth(const int year, const int month) {
  static constexpr int DAYS[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (month == 2) {
    const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    return leap ? 29 : 28;
  }
  return DAYS[(month - 1) % 12];
}

namespace {

bool equalsIgnoreCase(const char* a, const char* b) {
  for (; *a && *b; ++a, ++b) {
    char ca = *a, cb = *b;
    if (ca >= 'a' && ca <= 'z') ca -= 32;
    if (cb >= 'a' && cb <= 'z') cb -= 32;
    if (ca != cb) return false;
  }
  return *a == *b;
}

bool containsIgnoreCase(const char* haystack, const char* needle) {
  const size_t n = strlen(needle);
  for (; *haystack; ++haystack) {
    size_t i = 0;
    for (; i < n && haystack[i]; ++i) {
      char ca = haystack[i], cb = needle[i];
      if (ca >= 'a' && ca <= 'z') ca -= 32;
      if (cb >= 'a' && cb <= 'z') cb -= 32;
      if (ca != cb) break;
    }
    if (i == n) return true;
  }
  return false;
}

bool readDigits(const char* s, const int count, int& out) {
  out = 0;
  for (int i = 0; i < count; ++i) {
    if (s[i] < '0' || s[i] > '9') return false;
    out = out * 10 + (s[i] - '0');
  }
  return true;
}

// Truncate to fit `cap` bytes (with NUL) without splitting a UTF-8 sequence.
void copyUtf8(char* dst, const size_t cap, const char* src) {
  size_t len = strlen(src);
  if (len >= cap) {
    len = cap - 1;
    while (len > 0 && (static_cast<unsigned char>(src[len]) & 0xC0) == 0x80) --len;
  }
  memcpy(dst, src, len);
  dst[len] = '\0';
}

uint32_t fnv1a(const char* s) {
  uint32_t h = 2166136261u;
  for (; *s; ++s) {
    h ^= static_cast<unsigned char>(*s);
    h *= 16777619u;
  }
  return h;
}

// DTSTART/DTEND/EXDATE/RECURRENCE-ID value -> local day and minute (-1: date only).
bool parseDateTime(const char* params, const char* value, int32_t& day, int16_t& minute) {
  int y, mo, d;
  if (!readDigits(value, 4, y) || !readDigits(value + 4, 2, mo) || !readDigits(value + 6, 2, d)) return false;
  if (mo < 1 || mo > 12 || d < 1 || d > 31) return false;
  const bool dateOnly =
      (containsIgnoreCase(params, "VALUE=DATE") && !containsIgnoreCase(params, "VALUE=DATE-TIME")) || value[8] != 'T';
  if (dateOnly) {
    day = daysFromCivil(y, mo, d);
    minute = -1;
    return true;
  }
  int hh, mm, ss;
  if (!readDigits(value + 9, 2, hh) || !readDigits(value + 11, 2, mm) || !readDigits(value + 13, 2, ss)) return false;
  if (value[15] == 'Z') {
    const time_t utc = static_cast<time_t>(daysFromCivil(y, mo, d)) * 86400 + hh * 3600 + mm * 60 + ss;
    struct tm local;
    localtime_r(&utc, &local);
    day = daysFromCivil(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);
    minute = static_cast<int16_t>(local.tm_hour * 60 + local.tm_min);
  } else {
    day = daysFromCivil(y, mo, d);
    minute = static_cast<int16_t>(hh * 60 + mm);
  }
  return true;
}

void unescapeText(char* dst, const size_t cap, const char* src) {
  char tmp[SUMMARY_LEN * 2];
  size_t n = 0;
  for (; *src && n + 1 < sizeof(tmp); ++src) {
    char c = *src;
    if (c == '\\' && src[1]) {
      ++src;
      c = (*src == 'n' || *src == 'N') ? ' ' : *src;
    }
    if (c == '\t') c = ' ';
    tmp[n++] = c;
  }
  tmp[n] = '\0';
  copyUtf8(dst, cap, tmp);
}

}  // namespace

// --- ICS parser ---------------------------------------------------------------

void IcsParser::feed(const char* data, const size_t len) {
  for (size_t i = 0; i < len; ++i) {
    const char c = data[i];
    if (lineDone) {
      lineDone = false;
      if (c == ' ' || c == '\t') continue;  // folded continuation line
      processLine();
      lineLen = 0;
    }
    if (c == '\r') continue;
    if (c == '\n') {
      lineDone = true;
      continue;
    }
    if (lineLen < LINE_LEN - 1) line[lineLen++] = c;
  }
}

void IcsParser::finish() {
  if (lineLen > 0) processLine();
  lineLen = 0;
  lineDone = false;
}

void IcsParser::processLine() {
  line[lineLen] = '\0';
  if (lineLen == 0) return;
  size_t i = 0;
  while (line[i] && line[i] != ';' && line[i] != ':') ++i;
  if (!line[i]) return;
  const char* params = "";
  const char* value;
  if (line[i] == ';') {
    line[i] = '\0';
    params = line + i + 1;
    size_t j = i + 1;
    bool quoted = false;
    for (; line[j]; ++j) {
      if (line[j] == '"') quoted = !quoted;
      if (line[j] == ':' && !quoted) break;
    }
    if (!line[j]) return;
    line[j] = '\0';
    value = line + j + 1;
  } else {
    line[i] = '\0';
    value = line + i + 1;
  }
  handleProperty(line, params, value);
}

void IcsParser::handleProperty(const char* name, const char* params, const char* value) {
  if (equalsIgnoreCase(name, "BEGIN")) {
    if (equalsIgnoreCase(value, "VEVENT")) {
      inEvent = true;
      subDepth = 0;
      current = Event{};
      current.endDay = INT32_MIN;
    } else if (inEvent) {
      ++subDepth;
    }
    return;
  }
  if (equalsIgnoreCase(name, "END")) {
    if (inEvent && equalsIgnoreCase(value, "VEVENT")) {
      inEvent = false;
      if (current.hasStart) {
        if (current.endDay < current.startDay) current.endDay = current.startDay;
        ++events;
        sink(current, user);
      }
    } else if (inEvent && subDepth > 0) {
      --subDepth;
    }
    return;
  }
  if (!inEvent || subDepth > 0) return;

  int32_t day;
  int16_t minute;
  if (equalsIgnoreCase(name, "UID")) {
    current.uidHash = fnv1a(value);
  } else if (equalsIgnoreCase(name, "SUMMARY")) {
    unescapeText(current.summary, sizeof(current.summary), value);
  } else if (equalsIgnoreCase(name, "DTSTART")) {
    if (parseDateTime(params, value, day, minute)) {
      current.startDay = day;
      current.startMin = minute;
      current.hasStart = true;
    }
  } else if (equalsIgnoreCase(name, "DTEND")) {
    if (parseDateTime(params, value, day, minute)) {
      // All-day DTEND is exclusive; a timed event ending at midnight ends the day before.
      current.endDay = (minute <= 0) ? day - 1 : day;
    }
  } else if (equalsIgnoreCase(name, "RRULE")) {
    copyUtf8(current.rrule, sizeof(current.rrule), value);
  } else if (equalsIgnoreCase(name, "EXDATE")) {
    char buf[32];
    const char* p = value;
    while (*p && current.exdateCount < MAX_EXDATES) {
      size_t n = 0;
      while (p[n] && p[n] != ',' && n + 1 < sizeof(buf)) {
        buf[n] = p[n];
        ++n;
      }
      buf[n] = '\0';
      if (parseDateTime(params, buf, day, minute)) current.exdates[current.exdateCount++] = day;
      p += n;
      while (*p && *p != ',') ++p;
      if (*p == ',') ++p;
    }
  } else if (equalsIgnoreCase(name, "RECURRENCE-ID")) {
    if (parseDateTime(params, value, day, minute)) {
      current.isOverride = true;
      current.recurrenceDay = day;
    }
  } else if (equalsIgnoreCase(name, "STATUS")) {
    current.cancelled = equalsIgnoreCase(value, "CANCELLED");
  }
}

// --- cache lines --------------------------------------------------------------

bool worthCaching(const Event& event, const int32_t today) {
  if (event.cancelled && !event.isOverride) return false;
  if (event.startDay > today + 800) return false;
  if (event.rrule[0] == '\0' && !event.isOverride && event.endDay < today - 400) return false;
  return true;
}

size_t formatCacheLine(const Event& event, char* out, const size_t outLen) {
  size_t used = 0;
  auto append = [&](const char* fmt, auto... args) {
    if (used >= outLen) return;
    const int n = snprintf(out + used, outLen - used, fmt, args...);
    used = (n < 0) ? outLen : used + static_cast<size_t>(n);
  };
  if (event.isOverride) {
    append("X\t%08lx\t%ld\n", static_cast<unsigned long>(event.uidHash), static_cast<long>(event.recurrenceDay));
    if (event.cancelled) return used < outLen ? used : 0;
  }
  append("E\t%08lx\t%ld\t%d\t%ld\t%s\t", static_cast<unsigned long>(event.uidHash), static_cast<long>(event.startDay),
         event.startMin, static_cast<long>(event.endDay), event.rrule[0] ? event.rrule : "-");
  if (event.exdateCount == 0) append("%s", "-");
  for (int i = 0; i < event.exdateCount; ++i) append(i ? ",%ld" : "%ld", static_cast<long>(event.exdates[i]));
  append("\t%s\n", event.summary);
  return used < outLen ? used : 0;
}

bool parseCacheLine(char* line, CacheRecord& out) {
  char* fields[8];
  int count = 0;
  fields[count++] = line;
  for (char* p = line; *p && count < 8; ++p) {
    if (*p == '\t') {
      *p = '\0';
      fields[count++] = p + 1;
    }
  }
  for (char* p = fields[count - 1]; *p; ++p) {
    if (*p == '\n' || *p == '\r') {
      *p = '\0';
      break;
    }
  }
  out = CacheRecord{};
  if (fields[0][0] == 'X' && count >= 3) {
    out.isException = true;
    out.uidHash = static_cast<uint32_t>(strtoul(fields[1], nullptr, 16));
    out.exceptionDay = static_cast<int32_t>(strtol(fields[2], nullptr, 10));
    return true;
  }
  if (fields[0][0] != 'E' || count < 8) return false;
  out.uidHash = static_cast<uint32_t>(strtoul(fields[1], nullptr, 16));
  out.startDay = static_cast<int32_t>(strtol(fields[2], nullptr, 10));
  out.startMin = static_cast<int16_t>(strtol(fields[3], nullptr, 10));
  out.endDay = static_cast<int32_t>(strtol(fields[4], nullptr, 10));
  out.rrule = strcmp(fields[5], "-") == 0 ? "" : fields[5];
  if (strcmp(fields[6], "-") != 0) {
    char* p = fields[6];
    while (*p && out.exdateCount < MAX_EXDATES) {
      char* end;
      out.exdates[out.exdateCount++] = static_cast<int32_t>(strtol(p, &end, 10));
      if (end == p) break;
      p = (*end == ',') ? end + 1 : end;
    }
  }
  out.summary = fields[7];
  return true;
}

// --- recurrence -----------------------------------------------------------------

namespace {

struct Rule {
  enum Freq { NONE, DAILY, WEEKLY, MONTHLY, YEARLY } freq = NONE;
  int interval = 1;
  int count = 0;
  int32_t untilDay = INT32_MAX;
  int wkst = 1;  // Monday
  int byDayCount = 0;
  int8_t byDayN[7] = {};
  uint8_t byDayWd[7] = {};
  int byMonthDayCount = 0;
  int byMonthDay[8] = {};
  int byMonth = 0;
};

int weekdayCode(const char* s) {
  static constexpr const char* CODES[] = {"SU", "MO", "TU", "WE", "TH", "FR", "SA"};
  for (int i = 0; i < 7; ++i) {
    if (s[0] == CODES[i][0] && s[1] == CODES[i][1]) return i;
  }
  return -1;
}

bool parseRule(const char* text, Rule& r) {
  char buf[RRULE_LEN];
  copyUtf8(buf, sizeof(buf), text);
  char* save = nullptr;
  for (char* part = strtok_r(buf, ";", &save); part; part = strtok_r(nullptr, ";", &save)) {
    char* eq = strchr(part, '=');
    if (!eq) return false;
    *eq = '\0';
    const char* key = part;
    char* val = eq + 1;
    if (equalsIgnoreCase(key, "FREQ")) {
      if (equalsIgnoreCase(val, "DAILY")) r.freq = Rule::DAILY;
      else if (equalsIgnoreCase(val, "WEEKLY")) r.freq = Rule::WEEKLY;
      else if (equalsIgnoreCase(val, "MONTHLY")) r.freq = Rule::MONTHLY;
      else if (equalsIgnoreCase(val, "YEARLY")) r.freq = Rule::YEARLY;
      else return false;
    } else if (equalsIgnoreCase(key, "INTERVAL")) {
      r.interval = std::max(1, atoi(val));
    } else if (equalsIgnoreCase(key, "COUNT")) {
      r.count = std::max(0, atoi(val));
    } else if (equalsIgnoreCase(key, "UNTIL")) {
      int y, m, d;
      if (!readDigits(val, 4, y) || !readDigits(val + 4, 2, m) || !readDigits(val + 6, 2, d)) return false;
      r.untilDay = daysFromCivil(y, m, d);
    } else if (equalsIgnoreCase(key, "WKST")) {
      const int wd = weekdayCode(val);
      if (wd >= 0) r.wkst = wd;
    } else if (equalsIgnoreCase(key, "BYDAY")) {
      for (char* p = val; *p && r.byDayCount < 7;) {
        char* end;
        const long n = strtol(p, &end, 10);
        const int wd = weekdayCode(end);
        if (wd < 0) return false;
        r.byDayN[r.byDayCount] = static_cast<int8_t>(n);
        r.byDayWd[r.byDayCount] = static_cast<uint8_t>(wd);
        ++r.byDayCount;
        p = end + 2;
        if (*p == ',') ++p;
      }
    } else if (equalsIgnoreCase(key, "BYMONTHDAY")) {
      for (char* p = val; *p && r.byMonthDayCount < 8;) {
        char* end;
        r.byMonthDay[r.byMonthDayCount++] = static_cast<int>(strtol(p, &end, 10));
        if (end == p) return false;
        p = (*end == ',') ? end + 1 : end;
      }
    } else if (equalsIgnoreCase(key, "BYMONTH")) {
      r.byMonth = atoi(val);
      if (r.byMonth < 1 || r.byMonth > 12 || strchr(val, ',')) return false;
    } else {
      return false;  // BYSETPOS, BYWEEKNO, BYHOUR, ...: not supported
    }
  }
  return r.freq != Rule::NONE;
}

// nth (1-based, negative from the end) weekday of a month; INT32_MIN if none.
int32_t nthWeekday(const int year, const int month, const int wd, const int n) {
  const int32_t first = daysFromCivil(year, month, 1);
  const int dim = daysInMonth(year, month);
  int32_t d;
  if (n > 0) {
    d = first + (wd - weekday(first) + 7) % 7 + (n - 1) * 7;
  } else {
    const int32_t last = first + dim - 1;
    d = last - (weekday(last) - wd + 7) % 7 - (-n - 1) * 7;
  }
  return (d >= first && d < first + dim) ? d : INT32_MIN;
}

// Candidate days for one month of a MONTHLY or YEARLY rule, ascending.
int monthCandidates(const Rule& r, const int year, const int month, const int startDom, int32_t* out) {
  const int32_t first = daysFromCivil(year, month, 1);
  const int dim = daysInMonth(year, month);
  int n = 0;
  if (r.byDayCount > 0) {
    for (int i = 0; i < r.byDayCount; ++i) {
      if (r.byDayN[i] != 0) {
        const int32_t d = nthWeekday(year, month, r.byDayWd[i], r.byDayN[i]);
        if (d != INT32_MIN) out[n++] = d;
      } else {
        for (int32_t d = first + (r.byDayWd[i] - weekday(first) + 7) % 7; d < first + dim; d += 7) out[n++] = d;
      }
    }
  } else if (r.byMonthDayCount > 0) {
    for (int i = 0; i < r.byMonthDayCount; ++i) {
      const int md = r.byMonthDay[i] > 0 ? r.byMonthDay[i] : dim + r.byMonthDay[i] + 1;
      if (md >= 1 && md <= dim) out[n++] = first + md - 1;
    }
  } else if (startDom <= dim) {
    out[n++] = first + startDom - 1;
  }
  std::sort(out, out + n);
  n = static_cast<int>(std::unique(out, out + n) - out);
  return n;
}

}  // namespace

bool expandRecurrence(const char* rrule, const int32_t start, const int32_t span, const int32_t rangeStart,
                      const int32_t rangeEnd, const DayCallback callback, void* user) {
  Rule r;
  if (!parseRule(rrule, r)) return false;

  int produced = 0;
  bool done = false;
  // Candidates arrive in ascending order, so the first one past the range ends the walk.
  auto offer = [&](const int32_t s) {
    if (s < start) return;
    if (s > r.untilDay || s > rangeEnd || (r.count > 0 && produced >= r.count)) {
      done = true;
      return;
    }
    ++produced;
    if (s + span >= rangeStart) callback(s, user);
  };
  // Without COUNT, whole periods before the range can be skipped.
  const int32_t target = rangeStart - span;
  constexpr int MAX_PERIODS = 20000;

  int sy, sm, sd;
  civilFromDays(start, sy, sm, sd);

  switch (r.freq) {
    case Rule::DAILY: {
      int k = (r.count == 0 && target > start) ? (target - start) / r.interval : 0;
      for (int i = 0; i < MAX_PERIODS * 5 && !done; ++i, ++k) offer(start + static_cast<int32_t>(k) * r.interval);
      break;
    }
    case Rule::WEEKLY: {
      uint8_t mask = 0;
      for (int i = 0; i < r.byDayCount; ++i) mask |= 1u << r.byDayWd[i];
      if (mask == 0) mask = 1u << weekday(start);
      const int32_t ws0 = start - (weekday(start) - r.wkst + 7) % 7;
      int k = (r.count == 0 && target > ws0) ? std::max<int32_t>(0, (target - ws0) / (7 * r.interval) - 1) : 0;
      for (int i = 0; i < MAX_PERIODS && !done; ++i, ++k) {
        const int32_t ws = ws0 + static_cast<int32_t>(k) * 7 * r.interval;
        if (ws > rangeEnd) break;
        for (int off = 0; off < 7 && !done; ++off) {
          if (mask & (1u << ((r.wkst + off) % 7))) offer(ws + off);
        }
      }
      break;
    }
    case Rule::MONTHLY:
    case Rule::YEARLY: {
      const bool yearly = r.freq == Rule::YEARLY;
      const int step = yearly ? 12 * r.interval : r.interval;
      const int baseMonth = yearly && r.byMonth ? r.byMonth : sm;
      int m0 = sy * 12 + (baseMonth - 1);
      int k = 0;
      if (r.count == 0 && target > start) {
        int ty, tm, td;
        civilFromDays(target, ty, tm, td);
        k = std::max(0, ((ty * 12 + tm - 1) - m0) / step - 1);
      }
      int32_t candidates[40];
      for (int i = 0; i < MAX_PERIODS && !done; ++i, ++k) {
        const int mi = m0 + k * step;
        const int y = mi / 12;
        const int m = mi % 12 + 1;
        if (daysFromCivil(y, m, 1) > rangeEnd) break;
        const int n = monthCandidates(r, y, m, sd, candidates);
        for (int c = 0; c < n && !done; ++c) offer(candidates[c]);
      }
      break;
    }
    case Rule::NONE:
      return false;
  }
  return true;
}

// --- month view -------------------------------------------------------------------

void MonthEvents::begin(const int y, const int m) {
  year = y;
  month = m;
  count = 0;
  truncated = false;
  exceptionCount = 0;
  memset(perDay, 0, sizeof(perDay));
  firstDay = daysFromCivil(y, m, 1);
  lastDay = firstDay + daysInMonth(y, m) - 1;
}

void MonthEvents::addException(const CacheRecord& record) {
  if (exceptionCount >= MAX_EXCEPTIONS) return;
  if (record.exceptionDay < firstDay - 62 || record.exceptionDay > lastDay) return;
  exceptions[exceptionCount++] = Exception{record.uidHash, record.exceptionDay};
}

bool MonthEvents::isExcluded(const CacheRecord& record, const int32_t occurrenceStart) const {
  for (int i = 0; i < record.exdateCount; ++i) {
    if (record.exdates[i] == occurrenceStart) return true;
  }
  for (int i = 0; i < exceptionCount; ++i) {
    if (exceptions[i].uidHash == record.uidHash && exceptions[i].day == occurrenceStart) return true;
  }
  return false;
}

namespace {
struct ExpandContext {
  MonthEvents* month;
  const CacheRecord* record;
  int32_t span;
  int32_t firstDay;
  int32_t lastDay;
  void (*emit)(ExpandContext&, int32_t occurrenceStart);
};
}  // namespace

void MonthEvents::addEvent(const CacheRecord& record) {
  const int32_t span = std::min<int32_t>(std::max<int32_t>(record.endDay - record.startDay, 0), 62);
  ExpandContext ctx{this, &record, span, firstDay, lastDay, [](ExpandContext& c, const int32_t s) {
                      if (c.month->isExcluded(*c.record, s)) return;
                      for (int32_t d = std::max(s, c.firstDay); d <= std::min(s + c.span, c.lastDay); ++d) {
                        c.month->emit(*c.record, d == s ? d : -d);
                      }
                    }};
  const DayCallback callback = [](const int32_t s, void* user) {
    auto& c = *static_cast<ExpandContext*>(user);
    c.emit(c, s);
  };
  if (!record.rrule || record.rrule[0] == '\0' || !expandRecurrence(record.rrule, record.startDay, span, firstDay, lastDay, callback, &ctx)) {
    if (record.startDay + span >= firstDay && record.startDay <= lastDay) callback(record.startDay, &ctx);
  }
}

// `day` is negative for the continuation days of a multi-day event (shown as all-day).
void MonthEvents::emit(const CacheRecord& record, const int32_t day) {
  const bool firstOfEvent = day >= 0;
  const int32_t d = firstOfEvent ? day : -day;
  const int dom = static_cast<int>(d - firstDay) + 1;
  if (dom < 1 || dom > 31) return;
  if (perDay[dom] < 255) ++perDay[dom];
  if (count >= MAX_OCCURRENCES) {
    truncated = true;
    return;
  }
  Occurrence& o = items[count++];
  o.day = static_cast<uint8_t>(dom);
  o.startMin = firstOfEvent ? record.startMin : -1;
  copyUtf8(o.title, sizeof(o.title), record.summary ? record.summary : "");
}

void MonthEvents::sort() {
  std::stable_sort(items, items + count, [](const Occurrence& a, const Occurrence& b) {
    return a.day != b.day ? a.day < b.day : a.startMin < b.startMin;
  });
}

}  // namespace cal
