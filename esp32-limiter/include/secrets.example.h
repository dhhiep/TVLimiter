#pragma once
// Copy to include/secrets.h and fill in. secrets.h is git-ignored.
#define WIFI_SSID "your-wifi-name"
#define WIFI_PASS "your-wifi-password"
#define TV_IP     ""                // leave empty to auto-detect the LG TV (or set e.g. "192.168.0.117")
#define WEB_PIN   ""

// Optional fixed IP for the ESP32 itself (leave STATIC_IP "" to use DHCP).
// Choose an address outside the router's DHCP pool, or reserve it for the MAC in the router instead.
#define STATIC_IP      ""             // e.g. "192.168.0.150"
#define STATIC_GATEWAY "192.168.0.1"
#define STATIC_SUBNET  "255.255.255.0"
#define STATIC_DNS     "192.168.0.1"                // non-empty = web UI requires this PIN (recommended)
