#pragma once
// Persistent settings and usage in NVS flash (Preferences).
#include <Arduino.h>
#include "limiter_config.h"
#include "limiter_engine.h"

struct NetConfig {
  char tvIp[16] = "";
  char tvKey[80] = "";   // webOS client-key from pairing
};

namespace store {
void begin();
void loadConfig(Config& c, NetConfig& n);
void saveConfig(const Config& c);
void saveNet(const NetConfig& n);
void loadUsage(Engine& e);
void saveUsage(const Engine& e);
}  // namespace store
