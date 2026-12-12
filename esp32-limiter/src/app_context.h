#pragma once
#include <functional>
#include "config_store.h"
#include "limiter_config.h"
#include "limiter_engine.h"
#include "webos_tv.h"

// Everything the web UI and the main loop share.
struct App {
  Config cfg;
  NetConfig net;
  Engine engine{cfg};
  WebosTv tv;
  std::function<void(const char* why)> startKick;  // set by main
};
extern App app;
