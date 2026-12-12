#pragma once
// Plain C++ (no Arduino headers) so the limiter logic can be unit-tested on the host.
#include <cstdint>
#include <cstring>

// Per-app limits. 0 = inherit: session/cooldown from the global defaults, daily = no per-app cap
// (the all-apps daily total below still applies).
// Deliberately no default member initializers: keeps it an aggregate on the ESP32's older C++ standard.
struct AppLimit {
  char id[48];
  uint32_t session;    // seconds
  uint32_t daily;      // seconds
  uint32_t cooldown;   // seconds
  uint8_t schedMode;   // 0 = same as the General schedule, 1 = limits apply all day, 2 = only inside from..to
  uint8_t enforce;     // auto-close: 0 = same as General, 1 = on, 2 = off (monitor only). Sits in former padding: size unchanged
  uint16_t from;       // minutes after midnight (schedMode 2)
  uint16_t to;
};

// Layout used before per-app schedules existed; kept to migrate stored settings.
struct AppLimitV1 {
  char id[48];
  uint32_t session, daily, cooldown;
};

struct Config {
  static constexpr int kMaxApps = 12;

  bool enforce = false;            // default auto-close for apps set to "same as General"; starts in monitor-only mode
  uint32_t sessionLimit = 600;     // default seconds per session, for apps without their own
  bool sharedQuota = false;        // true: one daily total shared by all limited apps (General tab); false: per-app only
  uint32_t dailyLimit = 3600;      // the shared daily total, in seconds
  uint32_t cooldown = 300;         // default break after a session ends (seconds)
  uint32_t warn = 30;              // warn this many seconds before closing
  uint8_t method = 3;              // 0 = EXIT button, 1 = open Home, 2 = both, 3 = turn the TV off (default)
  bool scheduleEnabled = false;    // limits only apply inside limitFrom..limitTo
  uint16_t limitFrom = 6 * 60;     // minutes after midnight
  uint16_t limitTo = 20 * 60;
  bool autoRescan = true;          // TV unreachable for a while: scan the LAN and follow it to a new IP
  uint8_t appCount = 1;
  AppLimit apps[kMaxApps];

  Config() {
    std::memset(apps, 0, sizeof(apps));
    std::strncpy(apps[0].id, "youtube.leanback.v4", sizeof(apps[0].id) - 1);
  }

  // The limited app with this id, or nullptr.
  const AppLimit* findApp(const char* id) const {
    if (!id || !*id) return nullptr;
    for (int i = 0; i < appCount; i++)
      if (std::strcmp(apps[i].id, id) == 0) return &apps[i];
    return nullptr;
  }
};
