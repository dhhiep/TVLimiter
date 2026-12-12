#include "ssdp_scan.h"
#include <WiFi.h>
#include <WiFiClient.h>
#include <WiFiUdp.h>

static void sendSearch(WiFiUDP& udp) {
  // Same two searches the working Python PoC used: LG's own service type, then everything.
  static const char* const kTargets[] = {"urn:lge-com:service:webos-second-screen:1", "ssdp:all"};
  for (const char* st : kTargets) {
    String msg = String("M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 2\r\nST: ") + st + "\r\n\r\n";
    udp.beginPacket(IPAddress(239, 255, 255, 250), 1900);
    udp.write((const uint8_t*)msg.c_str(), msg.length());
    udp.endPacket();
  }
}

std::vector<ssdp::Found> ssdp::scan(uint32_t timeoutMs, const std::function<void()>& pump) {
  std::vector<Found> found;
  WiFiUDP udp;
  if (!udp.begin(49152 + (esp_random() % 10000))) return found;  // ephemeral source port, like a normal client
  const uint32_t start = millis();
  sendSearch(udp);
  bool resent = false;
  while (millis() - start < timeoutMs) {
    if (!resent && millis() - start > 1000) { sendSearch(udp); resent = true; }  // UDP is lossy
    // Drain everything queued: routers and other devices answer ssdp:all with dozens of packets,
    // and reading one per loop would overflow the socket queue and drop the TV's reply.
    while (udp.parsePacket() > 0) {
      char buf[640];
      int len = udp.read(buf, sizeof(buf) - 1);
      buf[len > 0 ? len : 0] = 0;
      String text(buf);
      text.toLowerCase();
      if (text.indexOf("webos") >= 0 || text.indexOf("lge") >= 0) {
        String ip = udp.remoteIP().toString();
        bool dup = false;
        for (auto& f : found) dup |= f.ip == ip;
        if (!dup) found.push_back({ip, "LG webOS (SSDP)"});
      }
    }
    if (pump) pump();
    delay(5);
  }
  udp.stop();

  // Fallback when multicast gets no answer: the TV listens on TCP 3001 (TLS websocket), so probe that
  // across the local /24. Slow (up to ~20 s) but independent of multicast filtering.
  if (found.empty()) {
    const IPAddress me = WiFi.localIP();
    const uint32_t probeStart = millis();
    for (int host = 1; host < 255 && millis() - probeStart < 25000; host++) {
      if (host == me[3]) continue;
      IPAddress ip(me[0], me[1], me[2], host);
      WiFiClient c;
      if (c.connect(ip, 3001, 90)) {
        found.push_back({ip.toString(), "port 3001 open"});
        c.stop();
      }
      if (pump) pump();
    }
  }
  return found;
}
