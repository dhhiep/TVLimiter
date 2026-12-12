// Host-side test of the limiter logic: g++ -std=c++17 -Isrc test/test_engine.cpp src/limiter_engine.cpp
#include <cassert>
#include <cstdio>
#include "limiter_engine.h"

static uint32_t now = 1000;
static Action step(Engine& e, int32_t sod, uint32_t day, bool yt, int sec = 1) {
  Action a;
  for (int i = 0; i < sec; i++) { now += 1000; a = e.tick(now, sod, day, true, yt); if (a.type != Action::None) return a; }
  return a;
}
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); return 1; } } while (0)

int main() {
  Config c; c.enforce = true; c.sessionLimit = 20; c.dailyLimit = 50; c.cooldown = 10; c.warn = 5;
  Engine e(c);
  const int32_t noon = 12 * 3600;

  // warn 5s before the 20s session limit, then kick
  Action a = step(e, noon, 20261211, true, 30);
  CHECK(a.type == Action::Warn && a.warnLeft <= 5);
  a = step(e, noon, 20261211, true, 30);
  CHECK(a.type == Action::Kick);
  CHECK(e.blockLeft(now) > 0 && !e.running());
  // reopening during the break is kicked immediately
  a = step(e, noon, 20261211, true, 2);
  CHECK(a.type == Action::Kick);
  // YouTube closed, break passes, reopen is allowed again
  step(e, noon, 20261211, false, 12);
  CHECK(e.blockLeft(now) == 0);
  a = step(e, noon, 20261211, true, 3);
  CHECK(a.type == Action::None && e.running());
  // second session ends at the session limit (total ~40s of the 50s daily quota)
  a = step(e, noon, 20261211, true, 40);
  while (a.type != Action::Kick) a = step(e, noon, 20261211, true, 1);
  CHECK(e.todaySec() >= 39 && e.todaySec() < 50);
  // third session is capped by the remaining daily quota (~10s) and ends as a daily-limit kick
  step(e, noon, 20261211, false, 12);
  a = step(e, noon, 20261211, true, 40);
  while (a.type != Action::Kick) a = step(e, noon, 20261211, true, 1);
  CHECK(e.dayBlocked() && e.blockLeft(now) == 0 && e.todaySec() >= 49);
  // reopening with the daily quota used up is kicked
  CHECK(step(e, noon, 20261211, true, 2).type == Action::Kick);
  // bonus: +30s lifts the daily cap
  e.addBonus(30, now);
  CHECK(e.dailyLimitToday() == 80 && !e.dayBlocked());
  CHECK(step(e, noon, 20261211, true, 2).type == Action::None);

  // monitor-only mode never acts
  Config m = c; m.enforce = false; Engine em(m);
  for (int i = 0; i < 100; i++) CHECK(step(em, noon, 20261211, true).type == Action::None);
  CHECK(em.todaySec() >= 99);

  // schedule 06:00-20:00: at 21:00 viewing is free and not counted
  Config s = c; s.scheduleEnabled = true; Engine es(s);
  for (int i = 0; i < 60; i++) CHECK(step(es, 21 * 3600, 20261211, true).type == Action::None);
  CHECK(es.todaySec() == 0 && !es.running());
  // inside the window it counts and limits
  a = step(es, 10 * 3600, 20261211, true, 60);
  CHECK(a.type == Action::Warn || a.type == Action::Kick);
  // overnight window 22:00-06:00
  Config o = c; o.scheduleEnabled = true; o.limitFrom = 22 * 60; o.limitTo = 6 * 60; Engine eo(o);
  CHECK(eo.restricted(23 * 3600) && eo.restricted(3 * 3600) && !eo.restricted(12 * 3600));
  // clock not synced -> always restricted
  CHECK(es.restricted(-1));

  // manual lock applies even outside the window
  Engine el(s); el.lockFor(60, now);
  a = step(el, 21 * 3600, 20261211, true, 2);
  CHECK(a.type == Action::Kick);

  // day rollover moves the total into history and resets
  Engine ed(m); step(ed, noon, 20261211, true, 10);
  step(ed, noon, 20261212, true, 1);
  CHECK(ed.day() == 20261212 && ed.history()[Engine::kHistory - 1].day == 20261211 && ed.history()[Engine::kHistory - 1].seconds >= 9);
  CHECK(ed.todaySec() <= 1);

  // a long stall is capped, not counted as watching
  Engine et(m); et.tick(now, noon, 20261211, true, true); now += 600000;
  et.tick(now, noon, 20261211, true, true);
  CHECK(et.todaySec() <= 5);

  // once a minute while watching: "N min left", counting down; then the warning, then the kick
  Config r = c; r.sessionLimit = 300; r.dailyLimit = 3600; r.warn = 10; Engine er(r);
  std::string seen;
  for (int i = 0; i < 400; i++) {
    now += 1000;
    Action x = er.tick(now, noon, 20261211, true, true);
    if (x.type == Action::Remind) seen += x.toast + ";";
    if (x.type == Action::Kick) break;
  }
  CHECK(seen == "YouTube: 4 min left;YouTube: 3 min left;YouTube: 2 min left;YouTube: 1 min left;");

  puts("ALL ENGINE TESTS PASSED");
  return 0;
}
