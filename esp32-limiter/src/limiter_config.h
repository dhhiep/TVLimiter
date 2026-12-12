#pragma once
// Plain C++ (no Arduino headers) so the limiter logic can be unit-tested on the host.
#include <cstdint>

struct Config {
  bool enforce = false;            // start in monitor-only mode; enable from the web UI
  uint32_t sessionLimit = 600;     // seconds per session
  uint32_t dailyLimit = 3600;      // seconds per day
  uint32_t cooldown = 300;         // break after a session ends (seconds)
  uint32_t warn = 30;              // warn this many seconds before closing
  uint8_t method = 3;              // 0 = EXIT button, 1 = open Home, 2 = both, 3 = turn the TV off (default)
  bool scheduleEnabled = false;    // limits only apply inside limitFrom..limitTo
  uint16_t limitFrom = 6 * 60;     // minutes after midnight
  uint16_t limitTo = 20 * 60;
  char trackedApps[256] = "youtube.leanback.v4";  // comma-separated webOS app ids sharing one quota
  bool autoRescan = true;          // TV unreachable for a while: scan the LAN and follow it to a new IP
};
