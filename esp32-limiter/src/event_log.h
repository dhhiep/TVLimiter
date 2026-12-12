#pragma once
// Small ring buffer of timestamped events shown in the web UI log (also mirrored to Serial).
#include <Arduino.h>

namespace evlog {
constexpr int kMax = 30;
void add(const String& msg);
int count();
const char* time(int i);  // 0 = newest
const char* text(int i);
}  // namespace evlog
