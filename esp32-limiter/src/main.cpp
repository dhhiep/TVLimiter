// ESP32-S3 YouTube time limiter for LG webOS TVs.
// Watches the TV's foreground app over the LAN, counts YouTube time, and closes it
// (EXIT button, falling back to Home) when the session/daily limit is reached.
#include <Arduino.h>
#include <WiFi.h>
#include "app_context.h"
#include "config_store.h"
#include "event_log.h"
#include "ssdp_scan.h"
#include "time_utils.h"
#include "web_ui.h"
#include "secrets.h"

App app;

// ---- closing YouTube: EXIT, check after 3 s, fall back to Home ----
static enum { kIdle, kCheck, kVerify } kickStage = kIdle;
static uint32_t kickAt = 0;

static void startKick(const char* why) {
  if (kickStage != kIdle || !app.tv.ready()) return;
  evlog::add(String("Closing app (") + why + ")");
  if (app.cfg.method == 3) {
    app.tv.powerOff();  // the family turns it back on with the remote; Wake-on-LAN is not used
  } else if (app.cfg.method == 1) {
    app.tv.launchHome();
  } else if (!app.tv.pressExit()) {
    evlog::add("EXIT socket not ready, opening Home");
    app.tv.launchHome();
  }
  kickStage = kCheck;
  kickAt = millis() + 3000;
}

static void kickLoop() {
  if (kickStage == kIdle || (int32_t)(millis() - kickAt) < 0) return;
  if (kickStage == kCheck) {
    if (app.cfg.method != 3 && (app.cfg.findApp(app.tv.app().c_str()) || app.cfg.method == 2)) {
      evlog::add("Opening Home");
      app.tv.launchHome();
    }
    kickStage = kVerify;
    kickAt = millis() + 2000;
  } else {
    evlog::add(app.cfg.findApp(app.tv.app().c_str()) ? "App STILL OPEN!" : "App closed");
    kickStage = kIdle;
  }
}

// ---- auto-detect the TV's IP ----
// Switches IP only when exactly one LG TV answers and it is not the current one; never guesses between several.
static bool autoDetectTv() {
  evlog::add("Scanning for the LG TV");
  auto found = ssdp::scan(3000, [] { webui::loop(); app.tv.loop(); });
  if (found.empty()) { evlog::add("No LG TV found"); return false; }
  for (auto& f : found)
    if (f.ip == app.net.tvIp) { evlog::add("TV answers at its current IP"); return false; }
  if (found.size() > 1) { evlog::add("Several LG TVs found: pick one in the web UI"); return false; }
  strlcpy(app.net.tvIp, found[0].ip.c_str(), sizeof(app.net.tvIp));
  store::saveNet(app.net);
  app.tv.setIp(app.net.tvIp);
  evlog::add(String("TV found at ") + app.net.tvIp);
  return true;
}

static void connectWifi() {
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
#ifdef STATIC_IP
  if (strlen(STATIC_IP) > 0) {  // fixed address so the web UI never moves; pick one outside the router's DHCP pool
    IPAddress ip, gw, mask, dns;
    if (ip.fromString(STATIC_IP) && gw.fromString(STATIC_GATEWAY) && mask.fromString(STATIC_SUBNET) && dns.fromString(STATIC_DNS))
      WiFi.config(ip, gw, mask, dns);
    else
      Serial.println("STATIC_* values in secrets.h are invalid, using DHCP");
  }
#endif
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.printf("Connecting to WiFi '%s'", WIFI_SSID);
  for (int i = 0; i < 60 && WiFi.status() != WL_CONNECTED; i++) {
    delay(500);
    Serial.print('.');
  }
  Serial.println();
  if (WiFi.status() == WL_CONNECTED) Serial.printf("WiFi OK, open http://%s/\n", WiFi.localIP().toString().c_str());
  else Serial.println("WiFi failed (will keep retrying in the background). Check include/secrets.h");
}

void setup() {
  Serial.begin(115200);
  delay(300);
  store::begin();
  strlcpy(app.net.tvIp, TV_IP, sizeof(app.net.tvIp));
  store::loadConfig(app.cfg, app.net);
  store::loadUsage(app.engine);
  connectWifi();
  timeutil::begin();
  app.startKick = startKick;
  webui::begin();
  app.tv.begin(app.net.tvIp, app.net.tvKey, [](const String& key) {
    strlcpy(app.net.tvKey, key.c_str(), sizeof(app.net.tvKey));
    store::saveNet(app.net);
  });
  if (!app.net.tvIp[0] && WiFi.status() == WL_CONNECTED) autoDetectTv();  // first boot, no IP configured
  evlog::add(app.cfg.enforce ? "Started: auto-close ON" : "Started: monitor only (enable Auto-close in the web UI)");
}

void loop() {
  webui::loop();
  app.tv.loop();
  kickLoop();

  static uint32_t lastTick = 0, lastSave = 0, lastWifiLog = 0, downSince = 0, lastScan = 0;
  const uint32_t now = millis();
  if (now - lastTick >= 1000) {
    lastTick = now;
    Action a = app.engine.tick(now, timeutil::secOfDay(), timeutil::dayKey(), app.tv.ready(), std::string(app.tv.ready() ? app.tv.app().c_str() : ""));
    if (kickStage == kIdle && a.type != Action::None) {
      if (!a.toast.empty()) app.tv.toast(a.toast.c_str());
      if (a.type == Action::Warn) evlog::add(String("Warning: ") + a.warnLeft + "s left");
      else if (a.type == Action::Remind) evlog::add(String("Reminder: ") + a.toast.c_str());
      else startKick(a.why.c_str());
    }
  }
  if (now - lastSave >= 60000) {  // persist usage once a minute, and only while it changed (flash wear)
    lastSave = now;
    if (app.engine.takeDirty()) store::saveUsage(app.engine);
  }
  // TV unreachable for 90 s: scan the LAN (at most once a minute) and follow it to its new address
  if (app.tv.ready()) downSince = 0;
  else if (!downSince) downSince = now ? now : 1;
  if (app.cfg.autoRescan && downSince && WiFi.status() == WL_CONNECTED && now - downSince > 90000 &&
      (!lastScan || now - lastScan > 60000)) {
    lastScan = now;
    autoDetectTv();
  }
  if (WiFi.status() != WL_CONNECTED && now - lastWifiLog > 30000) {
    lastWifiLog = now;
    Serial.println("WiFi disconnected, retrying");
  }
}
