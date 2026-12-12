# TVLimiter

Limit how long a child can watch YouTube (and any other app you pick) on an **LG webOS TV**, over the local network.

- Limits **per app** (YouTube by default; add FPT Play, Netflix, VTVGo... from a dropdown of the TV's own app list): each app gets its own session length, daily cap, break and limit schedule, shown as one tab with its own live session/today usage, controls (close, lock, unlock) and bonus minutes
- Optional **General** tab: one shared daily total across all limited apps (off by default), plus default session/break for apps that don't set their own
- A break after each session, during which YouTube cannot be reopened
- Warns on the TV, shows the minutes left every minute, then closes YouTube (or turns the TV off)
- Optional time window (e.g. limits only apply 06:00–20:00), manual lock, bonus minutes
- Web UI to change all of it

Verified on an LG 43NANO80ASA (webOS 4.1, firmware reports release 10.3.2). Other webOS TVs should behave similarly but are untested.

## What's in the repo

| Path | What it is |
|---|---|
| `esp32-limiter/` | **The real product**: ESP32-S3 firmware (PlatformIO/Arduino) with a built-in web UI. Runs 24/7 on a USB charger. |
| `tv_poc.py` | Proof-of-concept CLI for the Mac: discover, pair, info, watch, toast, enforce. |
| `dashboard.py`, `dashboard.html` | Web dashboard that runs on a Mac (prototype of the ESP32 logic). `dashboard.html` is also embedded into the firmware. |

Run **only one** limiter at a time (ESP32 *or* Mac dashboard). Two enforcing at once close YouTube twice and double-count.

## How it talks to the TV

LG webOS exposes the SSAP protocol over a WebSocket. This TV **only accepts TLS on port 3001** (`wss://<tv>:3001`, self-signed certificate, so certificate checks are skipped); plain `ws://:3000` is reset.

1. Register with a manifest. The TV shows an "Allow this device?" prompt once; the returned `client-key` is stored for later.
2. Subscribe to `getForegroundAppInfo` (current app) and `com.webos.media/getForegroundAppInfo` (play/pause state).
3. Show messages with `system.notifications/createToast`.
4. Close YouTube with one of the methods below.

### Ways to close YouTube (all tested on this TV)

| Method | Result |
|---|---|
| `system.launcher/close` | **Rejected**, `403 access denied` |
| Remote button `EXIT` (pointer socket) | Works, returns to Home |
| Launch `com.webos.app.home` | Works |
| `system/turnOff` | Works, TV goes to standby (turn it back on with the remote) |

The default is **turn the TV off**. It is configurable in the web UI ("Exit method").

### Things learned on the way

- YouTube's app id is `youtube.leanback.v4`.
- `playState` goes `starting → loaded → playing`, and reports `paused` for pause, but the pause report can lag.
- Standby TVs still answer ping and keep port 3001 open for a short while; "reachable" does not mean "on".
- SSDP discovery works with `ST: urn:lge-com:service:webos-second-screen:1`. From the ESP32 it only worked with an ephemeral source port.

## ESP32 firmware (`esp32-limiter/`)

Board used: ESP32-S3 (any ESP32 with WiFi should work; the PlatformIO env targets `esp32-s3-devkitc-1`). An Arduino Uno cannot do this: no WiFi, too little RAM, and no TLS.

### Setup

```bash
cd esp32-limiter
cp include/secrets.example.h include/secrets.h
# edit secrets.h: WIFI_SSID, WIFI_PASS, WEB_PIN (recommended), optional STATIC_IP
pip install platformio
pio run -t upload --upload-port /dev/cu.usbmodemXXXX     # find yours with: ls /dev/cu.*
```

`secrets.h` is git-ignored.

- `TV_IP` empty = auto-detect the TV (SSDP, with a TCP 3001 probe of the /24 as fallback). Set it to pin a specific TV.
- `STATIC_IP` gives the ESP32 a fixed address. Choose one outside the router's DHCP pool, or reserve the ESP32's MAC in the router instead.
- On first connect the TV asks you to approve the device. Press **Yes** with the remote.

Open `http://<esp32-ip>/` (the IP is printed on the serial console at 115200 baud).

### First run is monitor-only

Auto-close starts **Off**. Check that the page shows the right app and time, then turn **Auto-close On** and Save. Test with short limits first (Session max `0.5` min, Break `0.5`, Warn `5`), then set real values (10 min / 5 min / 30 s).

### Web UI settings

Limits per app (dropdown of the TV's apps + Add; a tab per app with live session/today usage, session max, daily max, break, auto-close, schedule, controls and both bonuses; blank = default / no cap), a General tab (all-apps controls and bonus, shared daily total toggle, defaults, warn-before, exit method, TV address, default schedule, auto-close and auto re-find TV; schedules can be all day or a time window, overnight windows supported). Controls: close now, lock 30 min / 1 h / custom and unlock (per app or all apps), bonuses, send a toast to the TV, TV IP + Scan, reset history. Saving shows a green "Saved" notice on the page (red on errors). `WEB_PIN` protects every `/api/*` call (sent as header `X-Pin`).

### Behaviour notes

- Time outside the schedule window is free and **not counted** toward the daily quota. Manual locks apply everywhere.
- A stall longer than 5 s between ticks is capped, so a hiccup is never counted as watching.
- Usage is saved to flash once a minute while it changes. The clock comes from NTP (`Asia/Saigon`, edit `time_utils.h` for another zone); until it syncs, limits always apply.
- If the TV is unreachable for 90 s, the ESP32 rescans and switches IP only when exactly one LG TV answers.
- Only the foreground app is watched, and only apps added under "Limits per app" count. Each app's session and break are independent: a break on Netflix does not stop YouTube. With the shared quota on, time in all limited apps also adds up to one daily total. Untracked apps, HDMI inputs (add the id with "Other app id…", e.g. `com.webos.app.hdmi1`) and phone casting are not limited unless added.
- Two kinds of bonus, kept apart:
  - **Daily bonus** (General tab: all apps; an app's tab: that app). Adds minutes to the daily cap (and the shared total), and ends the break so a new session can start. An all-apps bonus is recorded per app, so *Clear bonus* on an app's tab removes everything granted to that app.
  - **Session bonus** (an app's tab, "Extend this session": +5 / +15 / +30 min). Lengthens the session that is running right now (a 5 min session plus 15 becomes 20 min) without touching the daily numbers. It only works while that app is in the foreground and resets when the session ends.
  - Manual locks are never lifted by a bonus. Locks can be set per app or for all apps.
- Each app can follow the General schedule, apply all day, or use its own time window; outside its window that app is free and not counted.
- Auto-close is per app too: "Same as General" (the General tab's default), On, or Off (monitor only: the app is still counted but never closed).

### Tests

The limiter logic is plain C++ and tested on the host, without a TV:

```bash
cd esp32-limiter
g++ -std=c++17 -Wall -Isrc test/test_engine.cpp src/limiter_engine.cpp -o /tmp/test_engine && /tmp/test_engine
```

After editing `dashboard.html`, regenerate the embedded page: `python3 tools/embed-html.py`.

## Mac tools (`tv_poc.py`, `dashboard.py`)

```bash
python3 -m venv env && env/bin/pip install -r requirements.txt
env/bin/python tv_poc.py discover        # find the TV (SSDP)
env/bin/python tv_poc.py pair            # press Yes on the TV
env/bin/python tv_poc.py info            # system info, installed apps, current app
env/bin/python tv_poc.py watch           # live app + media events, cumulative usage
env/bin/python tv_poc.py toast "Hello"
env/bin/python tv_poc.py enforce --session-limit 10 --method exit
env/bin/python dashboard.py              # http://127.0.0.1:8080 (add --host 0.0.0.0 --pin 1234 for the LAN)
```

Pairing key and usage are kept in `tv_poc_state.json` (git-ignored). The macOS sandbox of some tools blocks LAN access; run these in a normal terminal.

## Limits and known gaps

- Only the apps you add are limited. A child can switch to an unselected app or to HDMI.
- Anyone who can reach the web UI without a PIN can change the limits; set `WEB_PIN`.
- Turning the TV off affects everyone watching; use EXIT or Home for a gentler close.
- The ESP32 does not wake the TV (no Wake-on-LAN).
- Toasts are English; non-ASCII text on the TV has not been verified.
- Tested on one TV model and firmware.
