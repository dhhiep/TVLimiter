#pragma once
// Limiter state machine: per-app and all-apps usage accounting, session/daily limits, per-app breaks,
// manual locks, bonus minutes and the optional "limits only apply inside a time window" schedule.
// Pure C++ (no Arduino) so it is unit-tested on the host.
#include <cstdint>
#include <string>
#include <vector>
#include "limiter_config.h"

struct SessionRecord {
  uint32_t startSod = 0, endSod = 0;  // seconds of day
  uint32_t secs = 0;
  std::string app;
  std::string reason;
};

struct DayTotal {
  uint32_t day = 0;      // yyyymmdd
  uint32_t seconds = 0;
};

// Usage and break state of one app (by id, so it survives edits of the app list).
struct AppState {
  std::string id;
  double daySec = 0, sess = 0;
  uint32_t bonus = 0;       // extra seconds this app may use today (all-apps grants + its own)
  uint32_t sessBonus = 0;   // extra seconds for the running session only; reset when a session starts
  uint32_t ownBonus = 0;    // the part granted to this app alone; only this part also raises the shared total
  bool blocked = false;
  bool manual = false;      // blocked by a manual lock (survives bonuses; applies outside the schedule)
  uint32_t blockEnd = 0;
};

struct Action {
  enum Type { None, Remind, Warn, Kick } type = None;  // Remind: once a minute, "N min left"
  uint32_t warnLeft = 0;
  std::string toast;     // text to show on the TV (may be empty)
  std::string why;       // log text for Kick
};

class Engine {
 public:
  static constexpr int kHistory = 7;
  static constexpr int kSessions = 8;
  static constexpr int kMaxStates = 16;

  explicit Engine(const Config& cfg) : cfg_(cfg) {}

  // nowMs: monotonic ms. secOfDay: -1 when the clock is not synced (limits then always apply).
  // dayKey: yyyymmdd or 0 when unknown. appId: foreground app id ("" if none).
  Action tick(uint32_t nowMs, int32_t secOfDay, uint32_t dayKey, bool tvUp, const std::string& appId);

  void lockFor(uint32_t sec, uint32_t nowMs);
  void unlock();
  void lockApp(const std::string& id, uint32_t sec, uint32_t nowMs);   // lock one app
  void unlockApp(const std::string& id);                                // ends that app's lock or break
  void addBonus(uint32_t sec);    // all apps: extra time for the shared total and every per-app cap; ends all breaks
  void addAppBonus(const std::string& id, uint32_t sec);  // one app: raises its cap and the shared total, ends its break
  void clearBonus();              // clears every bonus (all apps and per-app)
  void clearAppBonus(const std::string& id);
  bool extendSession(const std::string& id, uint32_t sec);  // longer running session of this app; false if it is not running
  void clearSessionBonus(const std::string& id);
  void resetUsage();

  bool running() const { return running_; }
  const std::string& currentApp() const { return curApp_; }
  uint32_t sessionSec() const;                       // current app's running session
  uint32_t todaySec() const { return (uint32_t)daySec_; }   // all limited apps together
  uint32_t bonusSec() const;                       // extra shared-total time today (all-apps grants + per-app grants)
  uint32_t appBonusSec(const std::string& id) const;   // extra time this one app may use today
  uint32_t appSessionExtra(const std::string& id) const;   // extra seconds on the running session
  uint32_t dailyLimitToday() const { return cfg_.dailyLimit + bonusSec(); }
  bool dayBlocked() const { return cfg_.sharedQuota && daySec_ >= dailyLimitToday(); }
  uint32_t blockLeft(uint32_t nowMs) const;          // manual lock
  const std::string& blockReason() const { return blockReason_; }
  bool restricted(int32_t secOfDay) const;                          // the General schedule
  bool restrictedFor(const AppLimit& a, int32_t secOfDay) const;    // this app's schedule (or the General one)
  uint32_t allBonusSec() const { return bonus_; }                   // the part of the bonus given to all apps

  // effective limits of one app (0 daily = no per-app cap)
  uint32_t sessionLimitOf(const AppLimit& a) const { return a.session ? a.session : cfg_.sessionLimit; }
  uint32_t cooldownOf(const AppLimit& a) const { return a.cooldown ? a.cooldown : cfg_.cooldown; }
  uint32_t dailyCapOf(const AppLimit& a) const;
  uint32_t appTodaySec(const std::string& id) const;
  uint32_t appBlockLeft(const std::string& id, uint32_t nowMs) const;
  bool appLocked(const std::string& id, uint32_t nowMs) const;

  // persistence
  bool takeDirty() { bool d = dirty_; dirty_ = false; return d; }
  uint32_t day() const { return curDay_; }
  void load(uint32_t day, uint32_t seconds, uint32_t bonus, const DayTotal* hist);
  void loadApp(const std::string& id, uint32_t seconds, uint32_t bonus, uint32_t ownBonus);
  const std::vector<AppState>& appStates() const { return states_; }
  const DayTotal* history() const { return hist_; }
  const SessionRecord& session(int i) const { return sessions_[(sessHead_ - 1 - i + kSessions * 2) % kSessions]; }
  int sessionCount() const { return sessCount_; }

 private:
  AppState& state(const std::string& id);
  const AppState* findState(const std::string& id) const;
  void startSession(int32_t sod, const std::string& app);
  void stopSession(int32_t sod, const char* reason);
  void rollover(uint32_t dayKey);

  const Config& cfg_;
  double daySec_ = 0;
  uint32_t bonus_ = 0, curDay_ = 0;
  bool running_ = false, warned_ = false, dirty_ = false, blockManual_ = false;
  uint32_t lastMs_ = 0, blockEnd_ = 0, remindedMin_ = 0;
  bool haveLast_ = false, blocked_ = false;
  int32_t sessStartSod_ = 0;
  std::string blockReason_, curApp_;
  std::vector<AppState> states_;
  DayTotal hist_[kHistory];
  SessionRecord sessions_[kSessions];
  int sessHead_ = 0, sessCount_ = 0;
};
