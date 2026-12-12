#!/usr/bin/env python3
"""Web dashboard (runs on the Mac): monitor and limit YouTube on an LG webOS TV.

  env/bin/python dashboard.py                 # http://127.0.0.1:8080  (this machine only)
  env/bin/python dashboard.py --host 0.0.0.0 --pin 1234   # expose to phones on the LAN

Pair first: `python tv_poc.py pair` (shares tv_poc_state.json), or accept the prompt on the TV.
Limits: max X min/session, Y min/day, Z min break after each close,
manual lock, optional time window. Config + usage persist in tv_poc_state.json.
"""

from __future__ import annotations

import argparse
import asyncio
import aiohttp
import ipaddress
import socket
import json
import time
from collections import deque
from datetime import date, datetime, timedelta
from pathlib import Path

from aiohttp import web
from aiowebostv import WebOsClient, WebOsTvError, WebOsTvPairError

from tv_poc import DEFAULT_IP, HOME_APP, Tracker, is_youtube, load_state, save_state, ssdp_discover

DEFAULT_CFG = {
    "enforce": True,          # bật/tắt tự động đá
    "session_limit": 600,     # giây/lần
    "daily_limit": 3600,      # giây/ngày
    "cooldown": 300,          # giây nghỉ sau khi bị đá
    "warn": 30,               # báo trước (giây)
    "method": "exit",         # exit | home | both
    "auto_rescan": True,      # TV unreachable for a while → rescan LAN, follow it to its new IP
    "schedule_enabled": False,  # True: chỉ áp giới hạn trong khung limit_from..limit_to, ngoài khung xem thoải mái
    "limit_from": "06:00",
    "limit_to": "20:00",
}
RESCAN_AFTER = 90      # seconds disconnected before the first rescan
RESCAN_EVERY = 60      # minimum seconds between rescans


async def probe_uuid(ip: str) -> str | None:
    """Ask a webOS TV for its deviceUUID using the pre-pairing hello message (no prompt on the TV)."""
    try:
        async with aiohttp.ClientSession() as s, s.ws_connect(f"wss://{ip}:3001", ssl=False, timeout=aiohttp.ClientWSTimeout(ws_close=3)) as ws:
            await ws.send_json({"id": "hello", "type": "hello", "payload": {}})
            msg = await asyncio.wait_for(ws.receive_json(), 4)
            return (msg.get("payload") or {}).get("deviceUUID")
    except Exception:  # noqa: BLE001
        return None


CFG_BOUNDS = {"session_limit": (10, 4 * 3600), "daily_limit": (10, 12 * 3600),
              "cooldown": (0, 4 * 3600), "warn": (0, 600)}


def parse_hm(v: str) -> int | None:
    """'HH:MM' -> minutes of day, None if malformed."""
    try:
        h, m = str(v).split(":")
        h, m = int(h), int(m)
        return h * 60 + m if 0 <= h < 24 and 0 <= m < 60 else None
    except ValueError:
        return None


async def scan_tvs() -> list[dict]:
    """Find LG webOS TVs: SSDP (labelled) + TCP probe of port 3001 across the local /24."""
    loop = asyncio.get_running_loop()
    probe = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        probe.connect(("8.8.8.8", 80))  # no packet sent; just picks the LAN interface
        local = probe.getsockname()[0]
    finally:
        probe.close()
    prefix = local.rsplit(".", 1)[0]
    sem = asyncio.Semaphore(100)

    async def check(ip: str) -> str | None:
        async with sem:
            try:
                _, w = await asyncio.wait_for(asyncio.open_connection(ip, 3001), 0.8)
                w.close()
                return ip
            except (OSError, asyncio.TimeoutError):
                return None

    ssdp_task = loop.run_in_executor(None, ssdp_discover, 3.0)
    ports = await asyncio.gather(*(check(f"{prefix}.{i}") for i in range(1, 255)))
    found: dict[str, str] = {ip: "port 3001 open" for ip in ports if ip}
    for ip in await ssdp_task:
        found[ip] = "LG webOS (SSDP)"
    return [{"ip": ip, "info": info} for ip, info in sorted(found.items(), key=lambda kv: tuple(map(int, kv[0].split("."))))]


def hms(sec: float) -> str:
    sec = max(0, int(sec))
    return f"{sec // 3600}:{sec % 3600 // 60:02d}:{sec % 60:02d}" if sec >= 3600 else f"{sec // 60:02d}:{sec % 60:02d}"


class Controller:
    def __init__(self, ip: str | None) -> None:
        self.st = load_state()
        self.ip = ip or self.st.get("tv_ip") or DEFAULT_IP
        self.cfg = {**DEFAULT_CFG, **{k: v for k, v in self.st.get("config", {}).items() if k in DEFAULT_CFG}}
        self.tracker = Tracker(self.st)
        self.client: WebOsClient | None = None
        self.events: deque[dict] = deque(maxlen=60)
        self.blocked_until = 0.0     # monotonic: nghỉ / khoá tay
        self.block_reason = ""
        self.block_manual = False
        self.down_since: float | None = None
        self.last_rescan = 0.0
        self.warned = False
        self.kicking = False
        self.error = ""
        self.play_state: str | None = None

    # ------------------------------------------------------------ helpers
    def ev(self, msg: str) -> None:
        self.events.appendleft({"t": datetime.now().strftime("%H:%M:%S"), "msg": msg})

    def save_cfg(self) -> None:
        self.st["config"] = self.cfg
        save_state(self.st)

    def day_blocked(self) -> bool:
        return self.tracker.today_total() >= self.daily_limit_today()

    def bonus(self) -> int:
        return int(self.tracker._day().get("bonus", 0))

    def daily_limit_today(self) -> float:
        return self.cfg["daily_limit"] + self.bonus()

    def restricted_now(self) -> bool:
        """Are limits active now? Schedule off = always. Schedule on = only inside
        limit_from..limit_to (overnight windows supported); outside it viewing is free and not counted."""
        if not self.cfg["schedule_enabled"]:
            return True
        a, b = parse_hm(self.cfg["limit_from"]), parse_hm(self.cfg["limit_to"])
        if a is None or b is None or a == b:
            return True
        n = datetime.now()
        cur = n.hour * 60 + n.minute
        return (a <= cur < b) if a < b else (cur >= a or cur < b)

    def block(self, secs: float, reason: str, manual: bool = False) -> None:
        """manual=True: manual lock, applies outside the window too. The post-session break only applies inside it."""
        self.blocked_until = time.monotonic() + secs
        self.block_reason = reason
        self.block_manual = manual

    def block_left(self) -> float:
        return max(0.0, self.blocked_until - time.monotonic())

    # --------------------------------------------------------- TV actions
    async def safe(self, coro, what: str):
        try:
            return await coro
        except Exception as e:  # noqa: BLE001
            self.ev(f"{what} failed: {e!r}")
            return None

    async def toast(self, text: str) -> None:
        if self.client and self.client.is_connected():
            await self.safe(self.client.send_message(text), "toast")

    async def kick(self, why: str) -> None:
        c = self.client
        if not c or not c.is_connected() or self.kicking:
            return
        self.kicking = True
        try:
            self.ev(f"Closing YouTube ({why}) via {self.cfg['method']}")
            m = self.cfg["method"]
            if m in ("exit", "both"):
                await self.safe(c.button("EXIT"), "EXIT")
            if m == "home":
                await self.safe(c.launch_app(HOME_APP), "Home")
            await asyncio.sleep(3)
            if is_youtube(c.tv_state.current_app_id):
                self.ev("YouTube still open → opening Home")
                await self.safe(c.launch_app(HOME_APP), "Home")
                await asyncio.sleep(2)
            ok = not is_youtube(c.tv_state.current_app_id)
            self.ev("YouTube closed" if ok else "YouTube STILL OPEN!")
        finally:
            self.kicking = False

    # ------------------------------------------------------ state callback
    async def on_state(self, s) -> None:
        app = s.current_app_id
        if app != self._prev_app:
            self.ev(f"App: {self._prev_app or '-'} → {app or '-'}")
            if is_youtube(app) and not is_youtube(self._prev_app):
                if self.restricted_now():
                    self.tracker.start()
                else:
                    self.ev("Outside limit window: free viewing, not counted")
                self.warned = False
            elif is_youtube(self._prev_app) and not is_youtube(app):
                el = self.tracker.stop("left_youtube")
                self.ev(f"YouTube closed, session {hms(el)}")
            self._prev_app = app
        ps = next((m.get("playState") for m in s.media_state if is_youtube(m.get("appId"))), None)
        if ps != self.play_state:
            self.play_state = ps
        if not s.is_on and self.tracker.started is not None:
            self.ev(f"TV off, session ended at {hms(self.tracker.stop('tv_off'))}")

    _prev_app: str | None = None

    # -------------------------------------------------------------- loops
    async def set_ip(self, ip: str) -> None:
        ip = str(ipaddress.IPv4Address(ip.strip()))  # raise ValueError nếu sai
        if ip == self.ip:
            return
        self.ip = ip
        self.st["tv_ip"] = ip
        save_state(self.st)
        self.ev(f"TV IP changed: {ip}")
        if self.client:
            await self.client.disconnect()  # connection_loop tự tạo client mới theo IP

    async def maybe_rescan(self) -> None:
        """TV unreachable for RESCAN_AFTER s: scan the LAN and follow the TV (matched by deviceUUID) to its new IP."""
        now = time.monotonic()
        if self.down_since is None:
            self.down_since = now
        if not self.cfg["auto_rescan"] or now - self.down_since < RESCAN_AFTER or now - self.last_rescan < RESCAN_EVERY:
            return
        self.last_rescan = now
        self.ev("TV unreachable, scanning the network…")
        try:
            found = [t for t in await scan_tvs() if t["ip"] != self.ip]
        except OSError as e:
            self.ev(f"Scan failed: {e!r}")
            return
        uuid = self.st.get("tv_uuid")
        if uuid:
            for t in found:
                if await probe_uuid(t["ip"]) == uuid:
                    self.ev(f"TV found at new IP {t['ip']}")
                    await self.set_ip(t["ip"])
                    return
        elif len([t for t in found if "SSDP" in t["info"]]) == 1:  # no UUID known yet: accept a single LG TV
            ip = next(t["ip"] for t in found if "SSDP" in t["info"])
            self.ev(f"TV found at new IP {ip}")
            await self.set_ip(ip)
            return
        self.ev("TV not found on the network")

    def _new_client(self) -> WebOsClient:
        c = WebOsClient(self.ip, client_key=self.st.get("client_key"))
        c.state_update_callbacks.append(self.on_state)
        return c

    async def connection_loop(self) -> None:
        self.client = self._new_client()
        while True:
            if self.client.host != self.ip:
                self.client = self._new_client()
            try:
                if not self.st.get("client_key"):
                    self.error = "Not paired: press Yes on the TV when the prompt appears"
                    self.ev(self.error)
                await self.client.connect()
                if self.client.client_key != self.st.get("client_key"):
                    self.st["client_key"] = self.client.client_key
                    save_state(self.st)
                    self.ev("Pairing OK")
                self.error = ""
                self.down_since = None
                uuid = self.client.tv_info.hello.get("deviceUUID")
                if uuid and uuid != self.st.get("tv_uuid"):
                    self.st["tv_uuid"] = uuid
                    save_state(self.st)
                self.ev("TV connected")
                while self.client.is_connected():
                    await asyncio.sleep(1)
                self.ev("TV connection lost")
            except WebOsTvPairError as e:
                # key không còn hợp lệ (đổi TV / reset TV) → xoá để lần sau pairing lại
                self.error = f"Pairing failed: {e}"
                self.st["client_key"] = None
                save_state(self.st)
                self.client = self._new_client()
            except WebOsTvError as e:
                self.error = f"Cannot connect to TV: {e!r}"
            if self.tracker.started is not None:
                self.ev(f"Session ended on disconnect: {hms(self.tracker.stop('disconnect'))}")
            self._prev_app = None
            self.play_state = None
            await self.maybe_rescan()
            await asyncio.sleep(5)

    async def tick_loop(self) -> None:
        while True:
            await asyncio.sleep(1)
            self.tracker.flush()
            c = self.client
            if not c or not c.is_connected() or self.kicking:
                continue
            yt = is_youtube(c.tv_state.current_app_id) and c.tv_state.is_on
            restricted = self.restricted_now()
            t = self.tracker
            # Chỉ tính giờ trong khung giờ giới hạn (vào/ra khung khi đang xem cũng xử lý ở đây)
            if yt and restricted and t.started is None:
                t.start()
                self.warned = False
                self.ev("Timer started (limit window began)")
            elif t.started is not None and not restricted:
                self.ev(f"Limit window ended, session {hms(t.stop('outside_window'))}. Free viewing")
            if not yt or not self.cfg["enforce"]:
                continue
            manual = self.block_left() > 0 and self.block_manual
            if manual or (restricted and (self.block_left() > 0 or self.day_blocked())):
                why = self.block_reason if self.block_left() > 0 else "daily quota used up"
                await self.toast("YouTube is locked: " + why)
                t.stop("blocked")
                await self.kick("reopened while locked: " + why)
                continue
            if not restricted:
                continue
            left = min(self.cfg["session_limit"] - t.session_elapsed(), self.daily_limit_today() - t.today_total())
            if 0 < left <= self.cfg["warn"] and not self.warned:
                self.warned = True
                await self.toast(f"YouTube closes in {int(left)} seconds")
                self.ev(f"Warning: {int(left)}s left")
            if left <= 0:
                daily = self.day_blocked()
                t.stop("limit_daily" if daily else "limit_session")
                if not daily:
                    self.block(self.cfg["cooldown"], f"on break for {hms(self.cfg['cooldown'])}")
                await self.toast("Time is up for YouTube!")
                await self.kick("time up: " + ("daily limit" if daily else "session limit"))

    # ------------------------------------------------------------- status
    def status(self) -> dict:
        c = self.client
        t = self.tracker
        connected = bool(c and c.is_connected())
        app = c.tv_state.current_app_id if connected else None
        usage = self.st["usage"]
        days = [(date.today() - timedelta(days=i)).isoformat() for i in range(6, -1, -1)]
        return {
            "connected": connected, "error": self.error, "ip": self.ip,
            "bonus": self.bonus(), "daily_limit_today": self.daily_limit_today(), "app": app,
            "tv_on": bool(connected and c.tv_state.is_on),
            "youtube": is_youtube(app), "play_state": self.play_state,
            "session": t.session_elapsed(), "today": t.today_total(),
            "block_left": self.block_left(), "restricted": self.restricted_now(), "block_reason": self.block_reason,
            "day_blocked": self.day_blocked(), "cfg": self.cfg,
            "history": [{"day": d, "secs": usage.get(d, {}).get("seconds", 0)
                         + (t._pending() if d == date.today().isoformat() else 0)} for d in days],
            "sessions": usage.get(date.today().isoformat(), {}).get("sessions", [])[-10:][::-1],
            "events": list(self.events),
        }


# ------------------------------------------------------------------ web
def make_app(ctl: Controller, pin: str | None) -> web.Application:
    @web.middleware
    async def auth(request: web.Request, handler):
        if pin and request.path.startswith("/api/") and request.headers.get("X-Pin") != pin:
            return web.json_response({"error": "Wrong PIN"}, status=401)
        return await handler(request)

    async def index(_):
        return web.Response(text=(Path(__file__).with_name("dashboard.html")).read_text(), content_type="text/html")

    async def status(_):
        return web.json_response(ctl.status())

    async def post_cfg(r):
        body = await r.json()
        for k, v in body.items():
            if k in CFG_BOUNDS:
                lo, hi = CFG_BOUNDS[k]
                ctl.cfg[k] = int(min(max(float(v), lo), hi))
            elif k in ("enforce", "schedule_enabled", "auto_rescan"):
                ctl.cfg[k] = bool(v)
            elif k in ("limit_from", "limit_to") and parse_hm(v) is not None:
                h, m = divmod(parse_hm(v), 60)
                ctl.cfg[k] = f"{h:02d}:{m:02d}"
            elif k == "method" and v in ("exit", "home", "both"):
                ctl.cfg[k] = v
        ctl.save_cfg()
        ctl.ev(f"Config changed: {json.dumps(body)}")
        return web.json_response(ctl.cfg)

    async def scan(_):
        return web.json_response({"tvs": await scan_tvs()})

    async def bonus(r):
        mins = float((await r.json()).get("minutes", 0))
        day = ctl.tracker._day()
        if mins <= 0:
            day["bonus"] = 0
            ctl.ev("Bonus cleared")
        else:
            day["bonus"] = int(day.get("bonus", 0) + min(mins, 240) * 60)
            if not ctl.block_manual:
                ctl.blocked_until = 0.0  # also ends the post-session break
            ctl.warned = False
            ctl.ev(f"Bonus +{mins:g} min (today total bonus {hms(day['bonus'])})")
        save_state(ctl.st)
        return web.json_response({"ok": True, "bonus": ctl.bonus()})

    async def set_ip(r):
        try:
            await ctl.set_ip(str((await r.json()).get("ip", "")))
        except ValueError:
            return web.json_response({"error": "Invalid IP"}, status=400)
        return web.json_response({"ok": True, "ip": ctl.ip})

    async def lock(r):
        mins = float((await r.json()).get("minutes", 30))
        ctl.block(mins * 60, f"manual lock {mins:g} min", manual=True)
        ctl.ev(f"Manual lock {mins:g} min")
        return web.json_response({"ok": True})

    async def unlock(_):
        ctl.blocked_until = 0.0
        ctl.ev("Unlocked")
        return web.json_response({"ok": True})

    async def toast(r):
        text = str((await r.json()).get("text", "")).strip()[:120]
        if text:
            await ctl.toast(text)
            ctl.ev(f"Toast: {text}")
        return web.json_response({"ok": bool(text)})

    async def kick(_):
        asyncio.create_task(ctl.kick("manual"))
        return web.json_response({"ok": True})

    async def reset(_):
        ctl.st["usage"] = {}
        ctl.tracker.started = ctl.tracker.started and time.monotonic()
        ctl.tracker.committed = 0.0
        save_state(ctl.st)
        ctl.ev("Usage reset")
        return web.json_response({"ok": True})

    async def start(app):
        app["tasks"] = [asyncio.create_task(ctl.connection_loop()), asyncio.create_task(ctl.tick_loop())]

    async def stop(app):
        for t in app["tasks"]:
            t.cancel()
        ctl.tracker.stop("dashboard_exit")
        if ctl.client:
            await ctl.client.disconnect()

    app = web.Application(middlewares=[auth])
    app.add_routes([web.get("/", index), web.get("/api/status", status), web.post("/api/config", post_cfg),
                    web.post("/api/lock", lock), web.post("/api/tv-ip", set_ip), web.post("/api/scan", scan), web.post("/api/bonus", bonus), web.post("/api/unlock", unlock), web.post("/api/toast", toast),
                    web.post("/api/kick", kick), web.post("/api/reset", reset)])
    app.on_startup.append(start)
    app.on_cleanup.append(stop)
    return app


def main() -> None:
    p = argparse.ArgumentParser()
    p.add_argument("--ip", default=None, help="override TV IP (default: IP saved from the dashboard)")
    p.add_argument("--host", default="127.0.0.1")
    p.add_argument("--port", type=int, default=8080)
    p.add_argument("--pin", default=None, help="required when --host is not 127.0.0.1")
    a = p.parse_args()
    if a.host not in ("127.0.0.1", "localhost") and not a.pin:
        raise SystemExit("Exposing to the LAN requires --pin, otherwise anyone can change the limits.")
    ctl = Controller(a.ip)
    web.run_app(make_app(ctl, a.pin), host=a.host, port=a.port, print=lambda *_: print(f"Dashboard: http://{a.host}:{a.port}"))


if __name__ == "__main__":
    main()
