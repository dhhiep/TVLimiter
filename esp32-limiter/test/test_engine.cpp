// Host-side test of the limiter logic: g++ -std=c++17 -Isrc test/test_engine.cpp src/limiter_engine.cpp
#include <cassert>
#include <cstdio>
#include "limiter_engine.h"

static uint32_t now = 1000;
static const char* YT = "youtube.leanback.v4";
static const char* NF = "netflix";

static Action step(Engine& e, int32_t sod, uint32_t day, const char* app, int sec = 1) {
  Action a;
  for (int i = 0; i < sec; i++) { now += 1000; a = e.tick(now, sod, day, true, app); if (a.type != Action::None) return a; }
  return a;
}
static void addApp(Config& c, const char* id, uint32_t session = 0, uint32_t daily = 0, uint32_t cooldown = 0) {
  AppLimit& a = c.apps[c.appCount++];
  std::memset(&a, 0, sizeof(a));
  std::strncpy(a.id, id, sizeof(a.id) - 1);
  a.session = session; a.daily = daily; a.cooldown = cooldown;
}
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); return 1; } } while (0)

int main() {
  const int32_t noon = 12 * 3600;
  const uint32_t D = 20261211;
  Config c; c.enforce = true; c.sharedQuota = true; c.sessionLimit = 20; c.dailyLimit = 50; c.cooldown = 10; c.warn = 5;
  Engine e(c);

  // YouTube (default app): warn 5s before the 20s session limit, then kick and start its break
  Action a = step(e, noon, D, YT, 30);
  CHECK(a.type == Action::Warn && a.warnLeft <= 5);
  a = step(e, noon, D, YT, 30);
  CHECK(a.type == Action::Kick);
  CHECK(e.appBlockLeft(YT, now) > 0 && !e.running());
  CHECK(step(e, noon, D, YT, 2).type == Action::Kick);         // reopening during the break is kicked
  step(e, noon, D, "", 12);                                    // closed; break passes
  CHECK(e.appBlockLeft(YT, now) == 0);
  CHECK(step(e, noon, D, YT, 3).type == Action::None && e.running());

  // an app that is not in the list is never limited or counted
  Engine ex(c);
  for (int i = 0; i < 200; i++) CHECK(step(ex, noon, D, "com.webos.app.browser").type == Action::None);
  CHECK(ex.todaySec() == 0 && !ex.running());

  // total daily limit (50s) across apps: third session is capped by what is left
  step(e, noon, D, "", 1);
  a = step(e, noon, D, YT, 40);
  while (a.type != Action::Kick) a = step(e, noon, D, YT, 1);
  step(e, noon, D, "", 12);
  a = step(e, noon, D, YT, 40);
  while (a.type != Action::Kick) a = step(e, noon, D, YT, 1);
  CHECK(e.dayBlocked() && e.todaySec() >= 49);
  CHECK(step(e, noon, D, YT, 2).type == Action::Kick);         // quota used up: kicked on reopen
  e.addBonus(30);
  CHECK(e.dailyLimitToday() == 80 && !e.dayBlocked());
  CHECK(step(e, noon, D, YT, 2).type == Action::None);

  // per-app limits: own session limit, own break, break of one app does not block the other
  Config p; p.enforce = true; p.sessionLimit = 600; p.dailyLimit = 3600; p.cooldown = 600; p.warn = 3;
  addApp(p, NF, 15, 0, 8);                        // Netflix: 15 s sessions, 8 s break
  Engine ep(p);
  a = step(ep, noon, D, NF, 40);
  while (a.type != Action::Kick) a = step(ep, noon, D, NF, 1);
  CHECK(ep.appBlockLeft(NF, now) > 0 && ep.appBlockLeft(YT, now) == 0);
  CHECK(step(ep, noon, D, NF, 2).type == Action::Kick);        // Netflix is on break
  CHECK(step(ep, noon, D, YT, 5).type == Action::None);        // YouTube is not (600 s default session)
  CHECK(ep.appTodaySec(NF) >= 14 && ep.appTodaySec(YT) >= 4);
  CHECK(ep.todaySec() == ep.appTodaySec(NF) + ep.appTodaySec(YT));   // total = sum of apps
  step(ep, noon, D, "", 10);
  CHECK(ep.appBlockLeft(NF, now) == 0);                        // Netflix break (8 s) is over

  // per-app daily cap (no per-app session override): ends without a break
  Config q; q.enforce = true; q.sessionLimit = 600; q.dailyLimit = 3600; q.warn = 3;
  addApp(q, NF, 0, 20, 0);                        // Netflix: 20 s per day
  Engine eq(q);
  a = step(eq, noon, D, NF, 60);
  while (a.type != Action::Kick) a = step(eq, noon, D, NF, 1);
  CHECK(eq.appTodaySec(NF) >= 19 && eq.appBlockLeft(NF, now) == 0);
  CHECK(step(eq, noon, D, NF, 2).type == Action::Kick);        // used up for today
  CHECK(step(eq, noon, D, YT, 3).type == Action::None);        // other apps unaffected
  eq.addBonus(30);                                             // bonus lifts the per-app cap too
  step(eq, noon, D, "", 1);
  CHECK(step(eq, noon, D, NF, 3).type == Action::None);

  // per-app bonus: ends only that app's break, raises its cap and the shared total
  Config pb; pb.enforce = true; pb.sharedQuota = true; pb.sessionLimit = 600; pb.dailyLimit = 30; pb.cooldown = 600; pb.warn = 3;
  addApp(pb, NF, 15, 40, 600);                    // Netflix: 15 s sessions, 40 s/day, 600 s break
  Engine eb(pb);
  a = step(eb, noon, D, NF, 40);
  while (a.type != Action::Kick) a = step(eb, noon, D, NF, 1);   // session limit -> Netflix break
  CHECK(eb.appBlockLeft(NF, now) > 0);
  eb.addAppBonus(YT, 20);                                        // bonus for ANOTHER app must not end Netflix's break
  CHECK(eb.appBlockLeft(NF, now) > 0 && eb.appBonusSec(YT) == 20 && eb.appBonusSec(NF) == 0);
  eb.addAppBonus(NF, 25);
  CHECK(eb.appBlockLeft(NF, now) == 0 && eb.appBonusSec(NF) == 25);
  CHECK(eb.dailyLimitToday() == 30 + 20 + 25 && eb.dailyCapOf(pb.apps[1]) == 40 + 25);
  CHECK(step(eb, noon, D, NF, 3).type != Action::Kick);          // can watch again
  eb.clearAppBonus(NF);
  CHECK(eb.appBonusSec(NF) == 0 && eb.dailyLimitToday() == 30 + 20);
  eb.clearBonus();
  CHECK(eb.bonusSec() == 0);

  // an all-apps bonus is recorded per app, so one app's Clear removes it for that app only
  Config pc; pc.enforce = true; pc.sharedQuota = true; pc.dailyLimit = 100;
  addApp(pc, NF, 0, 40, 0);                      // YouTube (default, no cap) + Netflix with a 40 s cap
  Engine ec(pc);
  ec.addBonus(60);
  CHECK(ec.appBonusSec(NF) == 60 && ec.appBonusSec(YT) == 60 && ec.allBonusSec() == 60 && ec.bonusSec() == 60);
  CHECK(ec.dailyCapOf(pc.apps[1]) == 100);
  ec.clearAppBonus(NF);
  CHECK(ec.appBonusSec(NF) == 0 && ec.appBonusSec(YT) == 60 && ec.dailyCapOf(pc.apps[1]) == 40);
  ec.addAppBonus(NF, 10);
  CHECK(ec.appBonusSec(NF) == 10 && ec.bonusSec() == 70);        // own grant also raises the shared total
  ec.clearBonus();
  CHECK(ec.appBonusSec(YT) == 0 && ec.appBonusSec(NF) == 0 && ec.bonusSec() == 0);

  // per-app schedule: Netflix is limited only 18:00-22:00, YouTube follows the (all-day) General schedule
  Config ps; ps.enforce = true; ps.sessionLimit = 10; ps.dailyLimit = 3600; ps.warn = 3;
  addApp(ps, NF, 0, 0, 0);
  ps.apps[1].schedMode = 2; ps.apps[1].from = 18 * 60; ps.apps[1].to = 22 * 60;
  Engine eps(ps);
  for (int i = 0; i < 60; i++) { Action x = step(eps, 10 * 3600, D, NF); CHECK(x.type != Action::Kick); }   // 10:00: Netflix is free
  CHECK(eps.appTodaySec(NF) == 0 && !eps.running());
  a = step(eps, 19 * 3600, D, NF, 30);                                                                   // 19:00: limited
  CHECK(a.type == Action::Warn || a.type == Action::Kick);
  Engine eps2(ps);
  a = step(eps2, 10 * 3600, D, YT, 30);                                                                  // YouTube inherits all-day
  while (a.type != Action::Kick) a = step(eps2, 10 * 3600, D, YT, 1);
  CHECK(eps.restrictedFor(ps.apps[1], 23 * 3600) == false && eps.restrictedFor(ps.apps[0], 23 * 3600) == true);
  ps.apps[1].schedMode = 1;                                                                              // all day override
  CHECK(eps.restrictedFor(ps.apps[1], 10 * 3600));
  ps.apps[1].schedMode = 2; ps.apps[1].from = 22 * 60; ps.apps[1].to = 6 * 60;                           // overnight
  CHECK(eps.restrictedFor(ps.apps[1], 23 * 3600) && eps.restrictedFor(ps.apps[1], 3 * 3600) && !eps.restrictedFor(ps.apps[1], 12 * 3600));

  // per-app manual lock: only that app, survives bonuses, applies outside the schedule, unlock ends it
  Config pl; pl.enforce = true; pl.sessionLimit = 600; pl.dailyLimit = 3600; pl.warn = 3; pl.scheduleEnabled = true;
  addApp(pl, NF);
  Engine elk(pl);
  elk.lockApp(NF, 60, now);
  CHECK(elk.appLocked(NF, now) && !elk.appLocked(YT, now));
  CHECK(step(elk, 21 * 3600, D, NF, 2).type == Action::Kick);      // 21:00 is outside the General window, still locked
  CHECK(step(elk, 21 * 3600, D, YT, 5).type != Action::Kick);      // YouTube unaffected
  elk.addBonus(60); elk.addAppBonus(NF, 60);
  CHECK(elk.appLocked(NF, now));                                    // bonuses do not lift a manual lock
  elk.unlockApp(NF);
  CHECK(!elk.appLocked(NF, now) && step(elk, 12 * 3600, D, NF, 3).type != Action::Kick);

  // per-app auto-close: Off keeps an app monitor-only, On enforces it even when General is off
  Config pe; pe.enforce = true; pe.sessionLimit = 10; pe.dailyLimit = 3600; pe.warn = 3;
  addApp(pe, NF); pe.apps[1].enforce = 2;                          // Netflix: monitor only
  Engine eme(pe);
  for (int i = 0; i < 60; i++) CHECK(step(eme, noon, D, NF).type != Action::Kick);
  CHECK(eme.appTodaySec(NF) >= 59);                                 // still counted
  a = step(eme, noon, D, YT, 30);                                   // YouTube follows General (on)
  while (a.type != Action::Kick) a = step(eme, noon, D, YT, 1);
  Config pf = pe; pf.enforce = false; pf.apps[0].enforce = 1;       // General off, YouTube forced on
  Engine ef(pf);
  a = step(ef, noon, D, YT, 30);
  while (a.type != Action::Kick) a = step(ef, noon, D, YT, 1);
  for (int i = 0; i < 60; i++) CHECK(step(ef, noon, D, NF).type != Action::Kick);   // Netflix is Off

  // session bonus: lengthens only the running session, leaves daily/shared untouched, resets with the session
  Config sb; sb.enforce = true; sb.sharedQuota = true; sb.sessionLimit = 20; sb.dailyLimit = 3600; sb.cooldown = 600; sb.warn = 3;
  addApp(sb, NF);
  Engine esb(sb);
  step(esb, noon, D, YT, 15);
  CHECK(!esb.extendSession(NF, 60));                                // Netflix is not the running app
  CHECK(esb.extendSession(YT, 30) && esb.appSessionExtra(YT) == 30);
  CHECK(esb.appBonusSec(YT) == 0 && esb.bonusSec() == 0);           // daily side untouched
  a = step(esb, noon, D, YT, 25);                                   // 40 s in: past the old 20 s limit, still running
  CHECK(a.type != Action::Kick && esb.running());
  a = step(esb, noon, D, YT, 30);
  while (a.type != Action::Kick) a = step(esb, noon, D, YT, 1);      // ends at ~50 s (20 + 30)
  CHECK(esb.appTodaySec(YT) >= 49 && esb.appTodaySec(YT) <= 52);
  step(esb, noon, D, "", 1);
  esb.clearAppBonus(YT); esb.unlockApp(YT);                         // new session starts without the extension
  step(esb, noon, D, YT, 1);
  CHECK(esb.appSessionExtra(YT) == 0);
  step(esb, noon, D, YT, 5);
  esb.extendSession(YT, 40); esb.clearSessionBonus(YT);
  CHECK(esb.appSessionExtra(YT) == 0);

  // switching between limited apps ends one session and starts another; usage adds to the total
  Engine es2(p);
  step(es2, noon, D, YT, 10); step(es2, noon, D, NF, 10);
  CHECK(es2.sessionCount() >= 1 && es2.currentApp() == NF && es2.todaySec() >= 19);

  // shared quota OFF (per-app only): the all-apps total is ignored, only per-app limits apply
  Config n; n.enforce = true; n.sharedQuota = false; n.sessionLimit = 600; n.dailyLimit = 20; n.warn = 3;
  Engine en(n);
  for (int i = 0; i < 120; i++) { Action x = step(en, noon, D, YT); CHECK(x.type != Action::Kick && x.type != Action::Warn); }
  CHECK(en.todaySec() >= 119 && !en.dayBlocked());

  // monitor-only mode never acts but still counts
  Config m = c; m.enforce = false; Engine em(m);
  for (int i = 0; i < 100; i++) CHECK(step(em, noon, D, YT).type == Action::None);
  CHECK(em.todaySec() >= 99);

  // schedule 06:00-20:00: outside it viewing is free and not counted
  Config s = c; s.scheduleEnabled = true; Engine es(s);
  for (int i = 0; i < 60; i++) CHECK(step(es, 21 * 3600, D, YT).type == Action::None);
  CHECK(es.todaySec() == 0 && !es.running());
  a = step(es, 10 * 3600, D, YT, 60);
  CHECK(a.type == Action::Warn || a.type == Action::Kick);
  Config o = c; o.scheduleEnabled = true; o.limitFrom = 22 * 60; o.limitTo = 6 * 60; Engine eo(o);
  CHECK(eo.restricted(23 * 3600) && eo.restricted(3 * 3600) && !eo.restricted(12 * 3600));
  CHECK(es.restricted(-1));                                    // clock not synced: always restricted

  // manual lock applies even outside the window
  Engine el(s); el.lockFor(60, now);
  CHECK(step(el, 21 * 3600, D, YT, 2).type == Action::Kick);

  // day rollover: totals move to history, per-app usage resets
  Engine ed(m); step(ed, noon, D, YT, 10); step(ed, noon, D + 1, YT, 1);
  CHECK(ed.day() == D + 1 && ed.history()[Engine::kHistory - 1].day == D && ed.history()[Engine::kHistory - 1].seconds >= 9);
  CHECK(ed.todaySec() <= 1 && ed.appTodaySec(YT) <= 1);

  // a long stall is capped, not counted as watching
  Engine et(m); et.tick(now, noon, D, true, YT); now += 600000;
  et.tick(now, noon, D, true, YT);
  CHECK(et.todaySec() <= 5);

  // once a minute while watching: "N min left", then the warning, then the kick
  Config r = c; r.sessionLimit = 300; r.dailyLimit = 3600; r.warn = 10; Engine er(r);
  std::string seen;
  for (int i = 0; i < 400; i++) {
    now += 1000;
    Action x = er.tick(now, noon, D, true, YT);
    if (x.type == Action::Remind) seen += x.toast + ";";
    if (x.type == Action::Kick) break;
  }
  CHECK(seen == "4 min left;3 min left;2 min left;1 min left;");

  puts("ALL ENGINE TESTS PASSED");
  return 0;
}
