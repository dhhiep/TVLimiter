#pragma once
// SSDP discovery of LG webOS TVs on the local network.
#include <Arduino.h>
#include <functional>
#include <vector>

namespace ssdp {
struct Found { String ip; String info; };
// Blocks up to timeoutMs. `pump` is called every ~20 ms so the TV socket and web server stay serviced.
std::vector<Found> scan(uint32_t timeoutMs, const std::function<void()>& pump);
}  // namespace ssdp
