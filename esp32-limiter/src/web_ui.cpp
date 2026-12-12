#include "web_ui.h"
#include <ArduinoJson.h>
#include <WebServer.h>
#include "app_context.h"
#include "event_log.h"
#include "ssdp_scan.h"
#include "time_utils.h"
#include "web_page.h"

#ifndef WEB_PIN
#define WEB_PIN ""
#endif

static WebServer server(80);

static bool authorized() {
  if (strlen(WEB_PIN) == 0) return true;
  if (server.header("X-Pin") == WEB_PIN) return true;
  server.send(401, "application/json", R"({"error":"Wrong PIN"})");
  return false;
}

static void sendJson(const JsonDocument& d, int code = 200) {
  String out;
  serializeJson(d, out);
  server.send(code, "application/json", out);
}

static String hm(uint16_t minutes) {
  char b[6];
  snprintf(b, sizeof(b), "%02u:%02u", minutes / 60, minutes % 60);
  return b;
}

static bool parseHm(const char* s, uint16_t& out) {
  int h, m;
  if (!s || sscanf(s, "%d:%d", &h, &m) != 2 || h < 0 || h > 23 || m < 0 || m > 59) return false;
  out = h * 60 + m;
  return true;
}

static String isoDay(uint32_t d) {  // 20261211 -> "2026-12-11" (what the page expects); "" when unknown
  if (!d) return "";
  char b[11];
  snprintf(b, sizeof(b), "%04u-%02u-%02u", d / 10000, d / 100 % 100, d % 100);
  return b;
}

static String fmtSod(uint32_t sod) {
  char b[9];
  snprintf(b, sizeof(b), "%02u:%02u:%02u", sod / 3600, sod % 3600 / 60, sod % 60);
  return b;
}

static void handleStatus() {
  if (!authorized()) return;
  Engine& e = app.engine;
  const uint32_t now = millis();
  JsonDocument d;
  d["connected"] = app.tv.ready();
  d["error"] = app.tv.error();
  d["ip"] = app.net.tvIp;
  d["app"] = app.tv.app();
  d["tv_on"] = app.tv.ready();
  const bool tracked = app.tv.ready() && app.cfg.findApp(app.tv.app().c_str()) != nullptr;
  d["tracked"] = tracked;
  d["youtube"] = tracked;  // older field name, still read by the Mac dashboard page
  d["app_title"] = app.tv.appTitle();
  if (app.tv.playState().length()) d["play_state"] = app.tv.playState(); else d["play_state"] = nullptr;
  d["session"] = e.sessionSec();
  d["today"] = e.todaySec();
  d["bonus"] = e.bonusSec();
  d["bonus_all"] = e.allBonusSec();
  d["daily_limit_today"] = e.dailyLimitToday();
  d["block_left"] = e.blockLeft(now);
  d["block_reason"] = e.blockReason();
  d["day_blocked"] = e.dayBlocked();
  d["restricted"] = e.restricted(timeutil::secOfDay());
  JsonObject c = d["cfg"].to<JsonObject>();
  c["enforce"] = app.cfg.enforce;
  c["session_limit"] = app.cfg.sessionLimit;
  c["daily_limit"] = app.cfg.dailyLimit;
  c["shared_quota"] = app.cfg.sharedQuota;
  c["cooldown"] = app.cfg.cooldown;
  c["warn"] = app.cfg.warn;
  c["method"] = app.cfg.method == 0 ? "exit" : app.cfg.method == 1 ? "home" : app.cfg.method == 2 ? "both" : "off";
  c["schedule_enabled"] = app.cfg.scheduleEnabled;
  c["limit_from"] = hm(app.cfg.limitFrom);
  c["limit_to"] = hm(app.cfg.limitTo);
  c["auto_rescan"] = app.cfg.autoRescan;

  JsonArray hist = d["history"].to<JsonArray>();
  const uint32_t today = timeutil::dayKey();
  for (int i = 0; i < Engine::kHistory - 1; i++) {  // 6 past days + today, oldest first
    const DayTotal& h = e.history()[i + 1];
    JsonObject o = hist.add<JsonObject>();
    o["day"] = isoDay(h.day);
    o["secs"] = h.seconds;
  }
  JsonObject t = hist.add<JsonObject>();
  t["day"] = isoDay(today);
  t["secs"] = e.todaySec();

  JsonArray lim = d["limited"].to<JsonArray>();  // live per-app usage for the tabs
  for (int i = 0; i < app.cfg.appCount; i++) {
    JsonObject o = lim.add<JsonObject>();
    o["id"] = app.cfg.apps[i].id;
    o["today"] = e.appTodaySec(app.cfg.apps[i].id);
    o["block_left"] = e.appBlockLeft(app.cfg.apps[i].id, now);
    o["bonus"] = e.appBonusSec(app.cfg.apps[i].id);
    o["sess_extra"] = e.appSessionExtra(app.cfg.apps[i].id);
    o["restricted"] = e.restrictedFor(app.cfg.apps[i], timeutil::secOfDay());
    o["locked"] = e.appLocked(app.cfg.apps[i].id, now);
    o["enforcing"] = app.cfg.apps[i].enforce == 1 || (app.cfg.apps[i].enforce == 0 && app.cfg.enforce);
  }

  JsonArray ss = d["sessions"].to<JsonArray>();
  for (int i = 0; i < e.sessionCount(); i++) {
    const SessionRecord& r = e.session(i);
    JsonObject o = ss.add<JsonObject>();
    o["start"] = fmtSod(r.startSod);
    o["end"] = fmtSod(r.endSod);
    o["secs"] = r.secs;
    o["end_reason"] = r.reason;
    o["app"] = app.tv.titleOf(r.app.c_str());
  }
  JsonArray ev = d["events"].to<JsonArray>();
  for (int i = 0; i < evlog::count(); i++) {
    JsonObject o = ev.add<JsonObject>();
    o["t"] = evlog::time(i);
    o["msg"] = evlog::text(i);
  }
  sendJson(d);
}

static bool readBody(JsonDocument& d) { return !deserializeJson(d, server.arg("plain")); }
static uint32_t clampU(JsonVariant v, uint32_t lo, uint32_t hi) {
  double x = v.as<double>();
  return x < lo ? lo : x > hi ? hi : (uint32_t)x;
}

static void handleConfig() {
  if (!authorized()) return;
  JsonDocument b;
  if (!readBody(b)) return server.send(400, "application/json", R"({"error":"bad json"})");
  Config& c = app.cfg;
  if (!b["session_limit"].isNull()) c.sessionLimit = clampU(b["session_limit"], 10, 4 * 3600);
  if (!b["daily_limit"].isNull()) c.dailyLimit = clampU(b["daily_limit"], 10, 12 * 3600);
  if (!b["cooldown"].isNull()) c.cooldown = clampU(b["cooldown"], 0, 4 * 3600);
  if (!b["warn"].isNull()) c.warn = clampU(b["warn"], 0, 600);
  if (!b["enforce"].isNull()) c.enforce = b["enforce"].as<bool>();
  if (!b["shared_quota"].isNull()) c.sharedQuota = b["shared_quota"].as<bool>();
  if (!b["auto_rescan"].isNull()) c.autoRescan = b["auto_rescan"].as<bool>();
  if (!b["schedule_enabled"].isNull()) c.scheduleEnabled = b["schedule_enabled"].as<bool>();
  const String m = b["method"] | "";
  if (m == "exit") c.method = 0; else if (m == "home") c.method = 1; else if (m == "both") c.method = 2; else if (m == "off") c.method = 3;
  uint16_t v;
  if (parseHm(b["limit_from"] | "", v)) c.limitFrom = v;
  if (parseHm(b["limit_to"] | "", v)) c.limitTo = v;
  store::saveConfig(c);
  evlog::add("Config changed");
  JsonDocument r; r["ok"] = true; sendJson(r);
}

static void ok() { JsonDocument r; r["ok"] = true; sendJson(r); }

void webui::begin() {
  const char* keys[] = {"X-Pin"};
  server.collectHeaders(keys, 1);
  server.on("/", HTTP_GET, [] { server.send_P(200, "text/html", kIndexHtml); });
  server.on("/api/status", HTTP_GET, handleStatus);
  server.on("/api/config", HTTP_POST, handleConfig);
  // POST {minutes, app?}: lock one app, or everything when "app" is omitted
  server.on("/api/lock", HTTP_POST, [] {
    if (!authorized()) return;
    JsonDocument b; readBody(b);
    double mins = b["minutes"] | 30.0;
    String id = b["app"] | "";
    if (id.length()) {
      if (!app.cfg.findApp(id.c_str())) return server.send(400, "application/json", R"({"error":"Unknown app"})");
      app.engine.lockApp(id.c_str(), (uint32_t)(mins * 60), millis());
      evlog::add(String("Locked ") + app.tv.titleOf(id) + " " + mins + " min");
    } else {
      app.engine.lockFor((uint32_t)(mins * 60), millis());
      evlog::add(String("Manual lock ") + mins + " min (all apps)");
    }
    ok();
  });
  server.on("/api/unlock", HTTP_POST, [] {
    if (!authorized()) return;
    JsonDocument b; readBody(b);
    String id = b["app"] | "";
    if (id.length()) { app.engine.unlockApp(id.c_str()); evlog::add("Unlocked " + app.tv.titleOf(id)); }
    else { app.engine.unlock(); evlog::add("Unlocked"); }
    ok();
  });
  server.on("/api/toast", HTTP_POST, [] {
    if (!authorized()) return;
    JsonDocument b; readBody(b);
    String text = b["text"] | "";
    text.trim();
    if (text.length()) { app.tv.toast(text.substring(0, 120)); evlog::add("Toast: " + text); }
    ok();
  });
  server.on("/api/kick", HTTP_POST, [] { if (!authorized()) return; if (app.startKick) app.startKick("manual"); ok(); });
  server.on("/api/reset", HTTP_POST, [] { if (!authorized()) return; app.engine.resetUsage(); store::saveUsage(app.engine); evlog::add("Usage reset"); ok(); });
  // POST {minutes, app?, kind?}
  //   kind "session": lengthens the RUNNING session of "app" (needs app; 409 if it is not running); minutes <= 0 removes it
  //   otherwise (daily): extra time today. With "app" for that app (and the shared total), without it for all apps;
  //   minutes <= 0 clears
  server.on("/api/bonus", HTTP_POST, [] {
    if (!authorized()) return;
    JsonDocument b; readBody(b);
    double mins = b["minutes"] | 0.0;
    String id = b["app"] | "";
    String kind = b["kind"] | "daily";
    if (id.length() && !app.cfg.findApp(id.c_str())) return server.send(400, "application/json", R"({"error":"Unknown app"})");
    const uint32_t sec = (uint32_t)(min(mins, 240.0) * 60);
    if (kind == "session") {
      if (!id.length()) return server.send(400, "application/json", R"({"error":"Pick an app"})");
      if (mins <= 0) { app.engine.clearSessionBonus(id.c_str()); evlog::add("Session extension cleared: " + app.tv.titleOf(id)); }
      else if (app.engine.extendSession(id.c_str(), sec)) evlog::add(String("Session +") + mins + " min: " + app.tv.titleOf(id));
      else return server.send(409, "application/json", R"({"error":"That app has no running session"})");
      return ok();
    }
    if (mins <= 0) {
      if (id.length()) app.engine.clearAppBonus(id.c_str()); else app.engine.clearBonus();
      evlog::add(id.length() ? "Bonus cleared: " + app.tv.titleOf(id) : String("All bonuses cleared"));
    } else if (id.length()) {
      app.engine.addAppBonus(id.c_str(), sec);
      evlog::add(String("Daily bonus +") + mins + " min: " + app.tv.titleOf(id));
    } else {
      app.engine.addBonus(sec);
      evlog::add(String("Daily bonus +") + mins + " min (all apps)");
    }
    store::saveUsage(app.engine);
    ok();
  });
  server.on("/api/scan", HTTP_POST, [] {
    if (!authorized()) return;
    evlog::add("Scanning for LG TVs");
    auto found = ssdp::scan(3000, [] { app.tv.loop(); });  // keep the TV socket serviced while waiting (no re-entrant handleClient)
    JsonDocument r;
    JsonArray tvs = r["tvs"].to<JsonArray>();
    for (auto& f : found) { JsonObject o = tvs.add<JsonObject>(); o["ip"] = f.ip; o["info"] = f.info; }
    sendJson(r);
  });
  // GET: every app on the TV (for the "add" dropdown) + the apps that have limits, with today's usage
  server.on("/api/apps", HTTP_GET, [] {
    if (!authorized()) return;
    JsonDocument r;
    JsonArray all = r["apps"].to<JsonArray>();
    for (const auto& x : app.tv.apps()) { JsonObject o = all.add<JsonObject>(); o["id"] = x.id; o["title"] = x.title; }
    JsonArray lim = r["limited"].to<JsonArray>();
    const uint32_t now = millis();
    for (int i = 0; i < app.cfg.appCount; i++) {
      const AppLimit& a = app.cfg.apps[i];
      JsonObject o = lim.add<JsonObject>();
      o["id"] = a.id;
      o["title"] = app.tv.titleOf(a.id);
      o["session"] = a.session;     // 0 = use the global default
      o["daily"] = a.daily;         // 0 = no per-app cap
      o["cooldown"] = a.cooldown;   // 0 = use the global default
      o["today"] = app.engine.appTodaySec(a.id);
      o["block_left"] = app.engine.appBlockLeft(a.id, now);
      o["bonus"] = app.engine.appBonusSec(a.id);
      o["sched"] = a.schedMode;     // 0 = same as General, 1 = all day, 2 = time window
      o["enforce"] = a.enforce;     // 0 = same as General, 1 = on, 2 = off
      o["from"] = hm(a.from);
      o["to"] = hm(a.to);
      o["eff_session"] = app.engine.sessionLimitOf(a);
      o["eff_cooldown"] = app.engine.cooldownOf(a);
    }
    sendJson(r);
  });
  // POST {apps:[{id,session,daily,cooldown}]}: replaces the whole list of limited apps (seconds, 0 = inherit)
  server.on("/api/tracked", HTTP_POST, [] {
    if (!authorized()) return;
    JsonDocument b; readBody(b);
    Config& c = app.cfg;
    AppLimit list[Config::kMaxApps];
    memset(list, 0, sizeof(list));
    int n = 0;
    for (JsonObject o : b["apps"].as<JsonArray>()) {
      String id = o["id"] | "";
      id.trim();
      if (!id.length() || id.length() >= sizeof(list[0].id) || n >= Config::kMaxApps) continue;
      bool dup = false;
      for (int i = 0; i < n; i++) dup |= id == list[i].id;
      if (dup) continue;
      strlcpy(list[n].id, id.c_str(), sizeof(list[n].id));
      list[n].session = o["session"].isNull() ? 0 : clampU(o["session"], 0, 4 * 3600);
      list[n].daily = o["daily"].isNull() ? 0 : clampU(o["daily"], 0, 12 * 3600);
      list[n].cooldown = o["cooldown"].isNull() ? 0 : clampU(o["cooldown"], 0, 4 * 3600);
      list[n].schedMode = o["sched"].isNull() ? 0 : (uint8_t)clampU(o["sched"], 0, 2);
      list[n].enforce = o["enforce"].isNull() ? 0 : (uint8_t)clampU(o["enforce"], 0, 2);
      uint16_t hmv;
      list[n].from = parseHm(o["from"] | "", hmv) ? hmv : 6 * 60;
      list[n].to = parseHm(o["to"] | "", hmv) ? hmv : 20 * 60;
      n++;
    }
    memcpy(c.apps, list, sizeof(list));
    c.appCount = n;
    store::saveConfig(c);
    evlog::add(String("Limited apps updated (") + n + ")");
    ok();
  });
  server.on("/api/tv-ip", HTTP_POST, [] {
    if (!authorized()) return;
    JsonDocument b; readBody(b);
    String ip = b["ip"] | "";
    IPAddress a;
    if (!a.fromString(ip)) return server.send(400, "application/json", R"({"error":"Invalid IP"})");
    strlcpy(app.net.tvIp, ip.c_str(), sizeof(app.net.tvIp));
    store::saveNet(app.net);
    app.tv.setIp(app.net.tvIp);
    evlog::add("TV IP changed: " + ip);
    ok();
  });
  server.begin();
}

void webui::loop() { server.handleClient(); }
