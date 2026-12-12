#include "limiter_engine.h"
#include <algorithm>
#include <limits>

bool Engine::restricted(int32_t sod) const {
  if (!cfg_.scheduleEnabled || sod < 0) return true;
  int cur = sod / 60;
  int a = cfg_.limitFrom, b = cfg_.limitTo;
  if (a == b) return true;
  return a < b ? (cur >= a && cur < b) : (cur >= a || cur < b);  // overnight windows supported
}

bool Engine::restrictedFor(const AppLimit& a, int32_t sod) const {
  if (a.schedMode == 0) return restricted(sod);
  if (a.schedMode == 1 || sod < 0 || a.from == a.to) return true;
  int cur = sod / 60;
  return a.from < a.to ? (cur >= a.from && cur < a.to) : (cur >= a.from || cur < a.to);
}

static uint32_t leftMs(uint32_t endMs, uint32_t nowMs) {
  int32_t d = (int32_t)(endMs - nowMs);
  return d > 0 ? (uint32_t)(d / 1000) + 1 : 0;
}

uint32_t Engine::blockLeft(uint32_t nowMs) const { return blocked_ ? leftMs(blockEnd_, nowMs) : 0; }

AppState& Engine::state(const std::string& id) {
  for (auto& s : states_) if (s.id == id) return s;
  if ((int)states_.size() >= kMaxStates) states_.erase(states_.begin());  // oldest entry makes room
  states_.push_back(AppState());
  states_.back().id = id;
  return states_.back();
}

const AppState* Engine::findState(const std::string& id) const {
  for (auto& s : states_) if (s.id == id) return &s;
  return nullptr;
}

uint32_t Engine::appTodaySec(const std::string& id) const {
  const AppState* s = findState(id);
  return s ? (uint32_t)s->daySec : 0;
}

uint32_t Engine::appBlockLeft(const std::string& id, uint32_t nowMs) const {
  const AppState* s = findState(id);
  return s && s->blocked ? leftMs(s->blockEnd, nowMs) : 0;
}

uint32_t Engine::sessionSec() const {
  const AppState* s = running_ ? findState(curApp_) : nullptr;
  return s ? (uint32_t)s->sess : 0;
}

void Engine::lockFor(uint32_t sec, uint32_t nowMs) {
  blocked_ = true;
  blockEnd_ = nowMs + sec * 1000;
  blockReason_ = "manual lock";
  blockManual_ = true;
}
void Engine::unlock() { blocked_ = false; }

void Engine::lockApp(const std::string& id, uint32_t sec, uint32_t nowMs) {
  AppState& s = state(id);
  s.blocked = true;
  s.manual = true;
  s.blockEnd = nowMs + sec * 1000;
}

void Engine::unlockApp(const std::string& id) {
  AppState& s = state(id);
  s.blocked = false;
  s.manual = false;
}

bool Engine::appLocked(const std::string& id, uint32_t nowMs) const {
  const AppState* s = findState(id);
  return s && s->blocked && s->manual && leftMs(s->blockEnd, nowMs) > 0;
}

uint32_t Engine::appBonusSec(const std::string& id) const {
  const AppState* s = findState(id);
  return s ? s->bonus : 0;
}

uint32_t Engine::bonusSec() const {
  uint32_t total = bonus_;
  for (const auto& s : states_) total += s.ownBonus;
  return total;
}

uint32_t Engine::dailyCapOf(const AppLimit& a) const {
  return a.daily ? a.daily + appBonusSec(a.id) : 0;
}

uint32_t Engine::appSessionExtra(const std::string& id) const {
  const AppState* s = findState(id);
  return s ? s->sessBonus : 0;
}

bool Engine::extendSession(const std::string& id, uint32_t sec) {
  if (!running_ || curApp_ != id) return false;
  state(id).sessBonus += sec;
  warned_ = false;
  dirty_ = true;
  return true;
}

void Engine::clearSessionBonus(const std::string& id) { state(id).sessBonus = 0; }

void Engine::addAppBonus(const std::string& id, uint32_t sec) {
  AppState& s = state(id);
  s.bonus += sec;
  s.ownBonus += sec;
  if (!s.manual) s.blocked = false;   // this app's break ends; other apps and a manual lock are untouched
  warned_ = false;
  dirty_ = true;
}

void Engine::clearAppBonus(const std::string& id) {
  AppState& s = state(id);
  s.bonus = 0;
  s.ownBonus = 0;
  dirty_ = true;
}

void Engine::addBonus(uint32_t sec) {
  bonus_ += sec;
  for (int i = 0; i < cfg_.appCount; i++) state(cfg_.apps[i].id).bonus += sec;   // recorded per app so a tab can clear it
  for (auto& s : states_) if (!s.manual) s.blocked = false;  // breaks end; manual locks stay
  warned_ = false;
  dirty_ = true;
}
void Engine::clearBonus() {
  bonus_ = 0;
  for (auto& s : states_) { s.bonus = 0; s.ownBonus = 0; }
  dirty_ = true;
}

void Engine::resetUsage() {
  daySec_ = 0;
  bonus_ = 0;
  states_.clear();
  for (auto& h : hist_) h = DayTotal();
  sessCount_ = 0;
  running_ = false;
  dirty_ = true;
}

void Engine::load(uint32_t day, uint32_t seconds, uint32_t bonus, const DayTotal* hist) {
  curDay_ = day;
  daySec_ = seconds;
  bonus_ = bonus;
  for (int i = 0; i < kHistory; i++) hist_[i] = hist[i];
}

void Engine::loadApp(const std::string& id, uint32_t seconds, uint32_t bonus, uint32_t ownBonus) {
  if (id.empty()) return;
  AppState& s = state(id);
  s.daySec = seconds;
  s.bonus = bonus;
  s.ownBonus = ownBonus;
}

void Engine::startSession(int32_t sod, const std::string& app) {
  running_ = true;
  warned_ = false;
  remindedMin_ = 0;
  curApp_ = app;
  state(app).sess = 0;
  state(app).sessBonus = 0;
  sessStartSod_ = sod < 0 ? 0 : sod;
}

void Engine::stopSession(int32_t sod, const char* reason) {
  if (!running_) return;
  running_ = false;
  SessionRecord& r = sessions_[sessHead_];
  const AppState* s = findState(curApp_);
  r.startSod = sessStartSod_;
  r.endSod = sod < 0 ? 0 : sod;
  r.secs = s ? (uint32_t)s->sess : 0;
  r.app = curApp_;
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
  for (auto& s : states_) { s.daySec = 0; s.bonus = 0; s.ownBonus = 0; }
  dirty_ = true;
}

Action Engine::tick(uint32_t nowMs, int32_t sod, uint32_t dayKey, bool tvUp, const std::string& appId) {
  Action act;
  double dt = haveLast_ ? std::min((nowMs - lastMs_) / 1000.0, 5.0) : 0.0;  // cap: a stall must not count as watching
  lastMs_ = nowMs;
  haveLast_ = true;
  rollover(dayKey);
  if (running_) {
    AppState& cur = state(curApp_);
    daySec_ += dt;
    cur.daySec += dt;
    cur.sess += dt;
    dirty_ = true;
  }

  const AppLimit* lim = tvUp ? cfg_.findApp(appId.c_str()) : nullptr;
  const bool restr = lim ? restrictedFor(*lim, sod) : restricted(sod);   // per-app schedule
  if (running_ && !tvUp) stopSession(sod, "disconnected");
  else if (running_ && !lim) stopSession(sod, "left app");
  else if (running_ && appId != curApp_) stopSession(sod, "switched app");
  else if (running_ && !restr) stopSession(sod, "limit window ended");
  if (lim && restr && !running_) startSession(sod, appId);

  const bool enforcing = lim && (lim->enforce == 1 || (lim->enforce == 0 && cfg_.enforce));   // per-app auto-close
  if (!lim || !enforcing) return act;

  AppState& st = state(appId);
  const uint32_t bl = blockLeft(nowMs);
  const uint32_t appBl = st.blocked ? leftMs(st.blockEnd, nowMs) : 0;
  const uint32_t cap = dailyCapOf(*lim);
  const bool appDailyDone = cap && st.daySec >= cap;
  const bool manual = bl > 0 && blockManual_;
  const bool appManual = appBl > 0 && st.manual;
  if (manual || appManual || (restr && (appBl > 0 || dayBlocked() || appDailyDone))) {
    std::string why = manual ? blockReason_ : appManual ? "locked" : appBl > 0 ? "on break" : dayBlocked() ? "daily quota used up" : "app daily limit used up";
    stopSession(sod, "blocked");
    act.type = Action::Kick;
    act.toast = "Locked: " + why;
    act.why = "reopened while locked: " + why;
    return act;
  }
  if (!restr) return act;

  const double inf = std::numeric_limits<double>::max();
  const double sessLeft = (double)sessionLimitOf(*lim) + st.sessBonus - st.sess;
  const double totalLeft = cfg_.sharedQuota ? (double)dailyLimitToday() - daySec_ : inf;
  const double appLeft = cap ? (double)cap - st.daySec : inf;
  const double left = std::min(sessLeft, std::min(totalLeft, appLeft));

  const uint32_t minsElapsed = (uint32_t)(st.sess / 60);
  if (minsElapsed > remindedMin_ && left > cfg_.warn) {  // each full minute watched: show what is left
    remindedMin_ = minsElapsed;
    act.type = Action::Remind;
    act.toast = std::to_string((uint32_t)((left + 59) / 60)) + " min left";
    return act;
  }
  if (left > 0 && left <= cfg_.warn && !warned_) {
    warned_ = true;
    act.type = Action::Warn;
    act.warnLeft = (uint32_t)left;
    act.toast = "Closing in " + std::to_string((uint32_t)left) + " seconds";
    return act;
  }
  if (left <= 0) {
    const bool total = cfg_.sharedQuota && totalLeft <= 0, appDaily = !total && appLeft <= 0;
    stopSession(sod, total ? "daily limit" : appDaily ? "app daily limit" : "session limit");
    if (!total && !appDaily) {  // only a plain session end starts a break, and only for this app
      st.blocked = true;
      st.manual = false;
      st.blockEnd = nowMs + cooldownOf(*lim) * 1000;
    }
    act.type = Action::Kick;
    act.toast = "Time is up!";
    act.why = total ? "time up: daily limit" : appDaily ? "time up: app daily limit" : "time up: session limit";
  }
  return act;
}
