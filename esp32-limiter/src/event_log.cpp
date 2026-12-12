#include "event_log.h"
#include <time.h>

namespace {
struct Entry { char t[9]; char msg[96]; };
Entry ring[evlog::kMax];
int head = 0, n = 0;
}  // namespace

void evlog::add(const String& msg) {
  Entry& e = ring[head];
  time_t now = ::time(nullptr);  // not evlog::time()
  if (now > 1700000000) {
    struct tm tm;
    localtime_r(&now, &tm);
    strftime(e.t, sizeof(e.t), "%H:%M:%S", &tm);
  } else {
    snprintf(e.t, sizeof(e.t), "+%lus", (unsigned long)(millis() / 1000));
  }
  strlcpy(e.msg, msg.c_str(), sizeof(e.msg));
  head = (head + 1) % kMax;
  if (n < kMax) n++;
  Serial.printf("[%s] %s\n", e.t, e.msg);
}

int evlog::count() { return n; }
const char* evlog::time(int i) { return ring[(head - 1 - i + kMax * 2) % kMax].t; }
const char* evlog::text(int i) { return ring[(head - 1 - i + kMax * 2) % kMax].msg; }
