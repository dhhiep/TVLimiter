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
  const bool tracked = app.tv.isTracked(app.cfg.trackedApps);
  d["tracked"] = tracked;
  d["youtube"] = tracked;  // older field name, still read by the Mac dashboard page
  d["app_title"] = app.tv.appTitle();
  if (app.tv.playState().length()) d["play_state"] = app.tv.playState(); else d["play_state"] = nullptr;
  d["session"] = e.sessionSec();
  d["today"] = e.todaySec();
  d["bonus"] = e.bonusSec();
  d["daily_limit_today"] = e.dailyLimitToday();
  d["block_left"] = e.blockLeft(now);
  d["block_reason"] = e.blockReason();
  d["day_blocked"] = e.dayBlocked();
  d["restricted"] = e.restricted(timeutil::secOfDay());
  JsonObject c = d["cfg"].to<JsonObject>();
  c["enforce"] = app.cfg.enforce;
  c["session_limit"] = app.cfg.sessionLimit;
  c["daily_limit"] = app.cfg.dailyLimit;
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

  JsonArray ss = d["sessions"].to<JsonArray>();
  for (int i = 0; i < e.sessionCount(); i++) {
    const SessionRecord& r = e.session(i);
    JsonObject o = ss.add<JsonObject>();
    o["start"] = fmtSod(r.startSod);
    o["end"] = fmtSod(r.endSod);
    o["secs"] = r.secs;
    o["end_reason"] = r.reason;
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
  server.on("/api/lock", HTTP_POST, [] {
    if (!authorized()) return;
    JsonDocument b; readBody(b);
    double mins = b["minutes"] | 30.0;
    app.engine.lockFor((uint32_t)(mins * 60), millis());
    evlog::add(String("Manual lock ") + mins + " min");
    ok();
  });
  server.on("/api/unlock", HTTP_POST, [] { if (!authorized()) return; app.engine.unlock(); evlog::add("Unlocked"); ok(); });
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
  server.on("/api/bonus", HTTP_POST, [] {
    if (!authorized()) return;
    JsonDocument b; readBody(b);
    double mins = b["minutes"] | 0.0;
    if (mins <= 0) { app.engine.clearBonus(); evlog::add("Bonus cleared"); }
    else { app.engine.addBonus((uint32_t)(min(mins, 240.0) * 60), millis()); evlog::add(String("Bonus +") + mins + " min"); }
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
  server.on("/api/apps", HTTP_GET, [] {
    if (!authorized()) return;
    JsonDocument r;
    JsonArray a = r["apps"].to<JsonArray>();
    for (const auto& x : app.tv.apps()) { JsonObject o = a.add<JsonObject>(); o["id"] = x.id; o["title"] = x.title; }
    r["tracked"] = app.cfg.trackedApps;
    sendJson(r);
  });
  server.on("/api/tracked", HTTP_POST, [] {
    if (!authorized()) return;
    JsonDocument b; readBody(b);
    String ids;
    for (JsonVariant v : b["ids"].as<JsonArray>()) {
      String id = v.as<String>();
      id.trim();
      if (!id.length() || id.indexOf(',') >= 0) continue;
      if (ids.length() + id.length() + 1 >= sizeof(app.cfg.trackedApps)) break;
      ids += (ids.length() ? "," : "") + id;
    }
    strlcpy(app.cfg.trackedApps, ids.c_str(), sizeof(app.cfg.trackedApps));
    store::saveConfig(app.cfg);
    evlog::add("Limited apps: " + (ids.length() ? ids : String("(none)")));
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
