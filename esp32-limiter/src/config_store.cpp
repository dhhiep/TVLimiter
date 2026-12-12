#include "config_store.h"
#include <Preferences.h>

static Preferences prefs;

void store::begin() { prefs.begin("limiter", false); }

void store::loadConfig(Config& c, NetConfig& n) {
  c.enforce = prefs.getBool("enforce", c.enforce);
  c.sessionLimit = prefs.getUInt("sess", c.sessionLimit);
  c.dailyLimit = prefs.getUInt("daily", c.dailyLimit);
  c.sharedQuota = prefs.getBool("shared", c.sharedQuota);
  c.cooldown = prefs.getUInt("cool", c.cooldown);
  c.warn = prefs.getUInt("warn", c.warn);
  c.method = prefs.getUChar("method", c.method);
  c.scheduleEnabled = prefs.getBool("sched", c.scheduleEnabled);
  c.limitFrom = prefs.getUShort("from", c.limitFrom);
  c.limitTo = prefs.getUShort("to", c.limitTo);
  c.autoRescan = prefs.getBool("rescan", c.autoRescan);
  uint8_t count = prefs.getUChar("appn", 255);
  if (count != 255) {                               // per-app limits
    c.appCount = count > Config::kMaxApps ? Config::kMaxApps : count;
    if (prefs.getBytesLength("applim2") == sizeof(c.apps)) {
      prefs.getBytes("applim2", c.apps, sizeof(c.apps));
    } else {                                        // stored before per-app schedules: widen, schedule = same as General
      AppLimitV1 old[Config::kMaxApps];
      memset(old, 0, sizeof(old));
      prefs.getBytes("applim", old, sizeof(old));
      memset(c.apps, 0, sizeof(c.apps));
      for (int i = 0; i < c.appCount; i++) {
        memcpy(c.apps[i].id, old[i].id, sizeof(old[i].id));
        c.apps[i].session = old[i].session;
        c.apps[i].daily = old[i].daily;
        c.apps[i].cooldown = old[i].cooldown;
      }
    }
  } else {                                          // older firmware stored a comma-separated id list
    String csv = prefs.getString("apps", "");
    if (csv.length()) {
      c.appCount = 0;
      memset(c.apps, 0, sizeof(c.apps));
      for (int start = 0; start <= (int)csv.length() && c.appCount < Config::kMaxApps;) {
        int comma = csv.indexOf(',', start);
        String id = csv.substring(start, comma < 0 ? csv.length() : comma);
        id.trim();
        if (id.length()) strlcpy(c.apps[c.appCount++].id, id.c_str(), sizeof(c.apps[0].id));
        if (comma < 0) break;
        start = comma + 1;
      }
    }
  }
  String ip = prefs.getString("tvip", n.tvIp);
  strlcpy(n.tvIp, ip.c_str(), sizeof(n.tvIp));
  String key = prefs.getString("tvkey", "");
  strlcpy(n.tvKey, key.c_str(), sizeof(n.tvKey));
}

void store::saveConfig(const Config& c) {
  prefs.putBool("enforce", c.enforce);
  prefs.putUInt("sess", c.sessionLimit);
  prefs.putUInt("daily", c.dailyLimit);
  prefs.putBool("shared", c.sharedQuota);
  prefs.putUInt("cool", c.cooldown);
  prefs.putUInt("warn", c.warn);
  prefs.putUChar("method", c.method);
  prefs.putBool("sched", c.scheduleEnabled);
  prefs.putUShort("from", c.limitFrom);
  prefs.putUShort("to", c.limitTo);
  prefs.putBool("rescan", c.autoRescan);
  prefs.putUChar("appn", c.appCount);
  prefs.putBytes("applim2", c.apps, sizeof(c.apps));
}

void store::saveNet(const NetConfig& n) {
  prefs.putString("tvip", n.tvIp);
  prefs.putString("tvkey", n.tvKey);
}

void store::loadUsage(Engine& e) {
  DayTotal hist[Engine::kHistory];
  prefs.getBytes("hist", hist, sizeof(hist));  // zero-filled when absent
  e.load(prefs.getUInt("uday", 0), prefs.getUInt("usec", 0), prefs.getUInt("ubonus", 0), hist);
  struct Rec { char id[48]; uint32_t sec; uint32_t bonus; uint32_t own; } recs[Engine::kMaxStates];
  memset(recs, 0, sizeof(recs));
  if (prefs.getBytesLength("uapps3") == sizeof(recs)) {
    prefs.getBytes("uapps3", recs, sizeof(recs));
    for (auto& r : recs) if (r.id[0]) e.loadApp(r.id, r.sec, r.bonus, r.own);
  } else {                                         // previous layout: {id, seconds, bonus}
    struct Old { char id[48]; uint32_t sec; uint32_t bonus; } old[Engine::kMaxStates];
    memset(old, 0, sizeof(old));
    prefs.getBytes("uapps2", old, sizeof(old));
    for (auto& r : old) if (r.id[0]) e.loadApp(r.id, r.sec, r.bonus, r.bonus);
  }
}

void store::saveUsage(const Engine& e) {
  prefs.putUInt("uday", e.day());
  prefs.putUInt("usec", e.todaySec());
  prefs.putUInt("ubonus", e.bonusSec());
  prefs.putBytes("hist", e.history(), sizeof(DayTotal) * Engine::kHistory);
  struct Rec { char id[48]; uint32_t sec; uint32_t bonus; uint32_t own; } recs[Engine::kMaxStates];
  memset(recs, 0, sizeof(recs));
  int i = 0;
  for (const auto& s : e.appStates()) {
    if (i >= Engine::kMaxStates) break;
    strlcpy(recs[i].id, s.id.c_str(), sizeof(recs[i].id));
    recs[i].sec = (uint32_t)s.daySec;
    recs[i].bonus = s.bonus;
    recs[i++].own = s.ownBonus;
  }
  prefs.putBytes("uapps3", recs, sizeof(recs));
}
