#pragma once
// Limiter state machine: usage accounting, session/daily limits, breaks, locks,
// bonus minutes and the optional "limits only apply inside a time window" schedule.
// Pure C++ (no Arduino) so it is unit-tested on the host. Mirrors dashboard.py.
#include <cstdint>
#include <string>
#include "limiter_config.h"

struct SessionRecord {
  uint32_t startSod = 0, endSod = 0;  // seconds of day
  uint32_t secs = 0;
  std::string reason;
};

struct DayTotal {
  uint32_t day = 0;      // yyyymmdd
  uint32_t seconds = 0;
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

  explicit Engine(const Config& cfg) : cfg_(cfg) {}

  // nowMs: monotonic ms. secOfDay: -1 when the clock is not synced (limits then always apply).
  // dayKey: yyyymmdd or 0 when unknown. tvUp/yt: TV connected / YouTube in the foreground.
  Action tick(uint32_t nowMs, int32_t secOfDay, uint32_t dayKey, bool tvUp, bool yt);

  void lockFor(uint32_t sec, uint32_t nowMs);
  void unlock();
  void addBonus(uint32_t sec, uint32_t nowMs);  // also ends the post-session break
  void clearBonus();
  void resetUsage();

  bool running() const { return running_; }
  uint32_t sessionSec() const { return (uint32_t)sess_; }
  uint32_t todaySec() const { return (uint32_t)daySec_; }
  uint32_t bonusSec() const { return bonus_; }
  uint32_t dailyLimitToday() const { return cfg_.dailyLimit + bonus_; }
  bool dayBlocked() const { return daySec_ >= dailyLimitToday(); }
  uint32_t blockLeft(uint32_t nowMs) const;
  const std::string& blockReason() const { return blockReason_; }
  bool restricted(int32_t secOfDay) const;

  // persistence
  bool takeDirty() { bool d = dirty_; dirty_ = false; return d; }
  uint32_t day() const { return curDay_; }
  void load(uint32_t day, uint32_t seconds, uint32_t bonus, const DayTotal* hist);
  const DayTotal* history() const { return hist_; }
  const SessionRecord& session(int i) const { return sessions_[(sessHead_ - 1 - i + kSessions * 2) % kSessions]; }
  int sessionCount() const { return sessCount_; }

 private:
  void startSession(int32_t sod);
  void stopSession(int32_t sod, const char* reason);
  void rollover(uint32_t dayKey);
  void block(uint32_t sec, uint32_t nowMs, const std::string& reason, bool manual);

  const Config& cfg_;
  double daySec_ = 0, sess_ = 0;
  uint32_t bonus_ = 0, curDay_ = 0;
  uint32_t remindedMin_ = 0;
  bool running_ = false, warned_ = false, dirty_ = false, blockManual_ = false;
  uint32_t lastMs_ = 0, blockEnd_ = 0;
  bool haveLast_ = false, blocked_ = false;
  int32_t sessStartSod_ = 0;
  std::string blockReason_;
  DayTotal hist_[kHistory];
  SessionRecord sessions_[kSessions];
  int sessHead_ = 0, sessCount_ = 0;
};
