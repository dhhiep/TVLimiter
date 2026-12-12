#pragma once
// Wall-clock helpers (NTP, Asia/Saigon). Return "unknown" until the clock is synced.
#include <Arduino.h>
#include <time.h>

namespace timeutil {
inline bool synced() { return time(nullptr) > 1700000000; }
inline void begin() { configTzTime("<+07>-7", "pool.ntp.org", "time.google.com"); }
inline int32_t secOfDay() {
  if (!synced()) return -1;
  time_t now = time(nullptr);
  struct tm tm;
  localtime_r(&now, &tm);
  return tm.tm_hour * 3600 + tm.tm_min * 60 + tm.tm_sec;
}
inline uint32_t dayKey() {
  if (!synced()) return 0;
  time_t now = time(nullptr);
  struct tm tm;
  localtime_r(&now, &tm);
  return (tm.tm_year + 1900) * 10000 + (tm.tm_mon + 1) * 100 + tm.tm_mday;
}
}  // namespace timeutil
