#include "config_store.h"
#include <Preferences.h>

static Preferences prefs;

void store::begin() { prefs.begin("limiter", false); }

void store::loadConfig(Config& c, NetConfig& n) {
  c.enforce = prefs.getBool("enforce", c.enforce);
  c.sessionLimit = prefs.getUInt("sess", c.sessionLimit);
  c.dailyLimit = prefs.getUInt("daily", c.dailyLimit);
  c.cooldown = prefs.getUInt("cool", c.cooldown);
  c.warn = prefs.getUInt("warn", c.warn);
  c.method = prefs.getUChar("method", c.method);
  c.scheduleEnabled = prefs.getBool("sched", c.scheduleEnabled);
  c.limitFrom = prefs.getUShort("from", c.limitFrom);
  c.limitTo = prefs.getUShort("to", c.limitTo);
  c.autoRescan = prefs.getBool("rescan", c.autoRescan);
  String apps = prefs.getString("apps", c.trackedApps);
  strlcpy(c.trackedApps, apps.c_str(), sizeof(c.trackedApps));
  String ip = prefs.getString("tvip", n.tvIp);
  strlcpy(n.tvIp, ip.c_str(), sizeof(n.tvIp));
  String key = prefs.getString("tvkey", "");
  strlcpy(n.tvKey, key.c_str(), sizeof(n.tvKey));
}

void store::saveConfig(const Config& c) {
  prefs.putBool("enforce", c.enforce);
  prefs.putUInt("sess", c.sessionLimit);
  prefs.putUInt("daily", c.dailyLimit);
  prefs.putUInt("cool", c.cooldown);
  prefs.putUInt("warn", c.warn);
  prefs.putUChar("method", c.method);
  prefs.putBool("sched", c.scheduleEnabled);
  prefs.putUShort("from", c.limitFrom);
  prefs.putUShort("to", c.limitTo);
  prefs.putBool("rescan", c.autoRescan);
  prefs.putString("apps", c.trackedApps);
}

void store::saveNet(const NetConfig& n) {
  prefs.putString("tvip", n.tvIp);
  prefs.putString("tvkey", n.tvKey);
}

void store::loadUsage(Engine& e) {
  DayTotal hist[Engine::kHistory];
  prefs.getBytes("hist", hist, sizeof(hist));  // zero-filled when absent
  e.load(prefs.getUInt("uday", 0), prefs.getUInt("usec", 0), prefs.getUInt("ubonus", 0), hist);
}

void store::saveUsage(const Engine& e) {
  prefs.putUInt("uday", e.day());
  prefs.putUInt("usec", e.todaySec());
  prefs.putUInt("ubonus", e.bonusSec());
  prefs.putBytes("hist", e.history(), sizeof(DayTotal) * Engine::kHistory);
}
