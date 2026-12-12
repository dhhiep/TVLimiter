#include "limiter_engine.h"
#include <algorithm>

bool Engine::restricted(int32_t sod) const {
  if (!cfg_.scheduleEnabled || sod < 0) return true;
  int cur = sod / 60;
  int a = cfg_.limitFrom, b = cfg_.limitTo;
  if (a == b) return true;
  return a < b ? (cur >= a && cur < b) : (cur >= a || cur < b);  // overnight windows supported
}

uint32_t Engine::blockLeft(uint32_t nowMs) const {
  if (!blocked_) return 0;
  int32_t d = (int32_t)(blockEnd_ - nowMs);
  return d > 0 ? (uint32_t)(d / 1000) + 1 : 0;
}

void Engine::block(uint32_t sec, uint32_t nowMs, const std::string& reason, bool manual) {
  blocked_ = true;
  blockEnd_ = nowMs + sec * 1000;
  blockReason_ = reason;
  blockManual_ = manual;
}

void Engine::lockFor(uint32_t sec, uint32_t nowMs) { block(sec, nowMs, "manual lock", true); }
void Engine::unlock() { blocked_ = false; }
void Engine::addBonus(uint32_t sec, uint32_t nowMs) {
  bonus_ += sec;
  if (!blockManual_) blocked_ = false;
  warned_ = false;
  dirty_ = true;
  (void)nowMs;
}
void Engine::clearBonus() { bonus_ = 0; dirty_ = true; }
void Engine::resetUsage() {
  daySec_ = sess_ = 0;
  bonus_ = 0;
  for (auto& h : hist_) h = DayTotal();
  sessCount_ = 0;
  dirty_ = true;
}

void Engine::load(uint32_t day, uint32_t seconds, uint32_t bonus, const DayTotal* hist) {
  curDay_ = day;
  daySec_ = seconds;
  bonus_ = bonus;
  for (int i = 0; i < kHistory; i++) hist_[i] = hist[i];
}

void Engine::startSession(int32_t sod) {
  running_ = true;
  warned_ = false;
  remindedMin_ = 0;
  sess_ = 0;
  sessStartSod_ = sod < 0 ? 0 : sod;
}

void Engine::stopSession(int32_t sod, const char* reason) {
  if (!running_) return;
  running_ = false;
  SessionRecord& r = sessions_[sessHead_];
  r.startSod = sessStartSod_;
  r.endSod = sod < 0 ? 0 : sod;
  r.secs = (uint32_t)sess_;
  r.reason = reason;
  sessHead_ = (sessHead_ + 1) % kSessions;
  sessCount_ = std::min(sessCount_ + 1, kSessions);
  dirty_ = true;
}

void Engine::rollover(uint32_t dayKey) {
  if (dayKey == 0 || dayKey == curDay_) return;
  if (curDay_ != 0) {
    for (int i = 0; i < kHistory - 1; i++) hist_[i] = hist_[i + 1];
    hist_[kHistory - 1].day = curDay_;
    hist_[kHistory - 1].seconds = (uint32_t)daySec_;
  }
  curDay_ = dayKey;
  daySec_ = 0;
  bonus_ = 0;
  dirty_ = true;
}

Action Engine::tick(uint32_t nowMs, int32_t sod, uint32_t dayKey, bool tvUp, bool yt) {
  Action act;
  double dt = haveLast_ ? std::min((nowMs - lastMs_) / 1000.0, 5.0) : 0.0;  // cap: a stall must not count as watching
  lastMs_ = nowMs;
  haveLast_ = true;
  rollover(dayKey);
  if (running_) {
    daySec_ += dt;
    sess_ += dt;
    dirty_ = true;
  }

  const bool restr = restricted(sod);
  if (running_ && !tvUp) stopSession(sod, "disconnected");
  else if (running_ && !yt) stopSession(sod, "left youtube");
  else if (running_ && !restr) stopSession(sod, "limit window ended");
  if (tvUp && yt && restr && !running_) startSession(sod);

  if (!tvUp || !yt || !cfg_.enforce) return act;

  const uint32_t bl = blockLeft(nowMs);
  const bool manual = bl > 0 && blockManual_;
  if (manual || (restr && (bl > 0 || dayBlocked()))) {
    std::string why = bl > 0 ? blockReason_ : "daily quota used up";
    stopSession(sod, "blocked");
    act.type = Action::Kick;
    act.toast = "YouTube is locked: " + why;
    act.why = "reopened while locked: " + why;
    return act;
  }
  if (!restr) return act;

  double left = std::min((double)cfg_.sessionLimit - sess_, (double)dailyLimitToday() - daySec_);
  const uint32_t minsElapsed = (uint32_t)(sess_ / 60);
  if (minsElapsed > remindedMin_ && left > cfg_.warn) {  // each full minute watched: show what is left
    remindedMin_ = minsElapsed;
    const uint32_t minsLeft = (uint32_t)((left + 59) / 60);
    act.type = Action::Remind;
    act.toast = "YouTube: " + std::to_string(minsLeft) + (minsLeft == 1 ? " min left" : " min left");
    return act;
  }
  if (left > 0 && left <= cfg_.warn && !warned_) {
    warned_ = true;
    act.type = Action::Warn;
    act.warnLeft = (uint32_t)left;
    act.toast = "YouTube closes in " + std::to_string((uint32_t)left) + " seconds";
    return act;
  }
  if (left <= 0) {
    const bool daily = dayBlocked();
    stopSession(sod, daily ? "daily limit" : "session limit");
    if (!daily) block(cfg_.cooldown, nowMs, "on break", false);
    act.type = Action::Kick;
    act.toast = "Time is up for YouTube!";
    act.why = daily ? "time up: daily limit" : "time up: session limit";
  }
  return act;
}
