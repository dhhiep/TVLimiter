#!/usr/bin/env python3
"""PoC: giới hạn thời gian xem YouTube trên LG webOS TV qua LAN (aiowebostv).

Subcommands (chạy theo thứ tự để kiểm chứng từng chức năng):
  discover   Tìm TV bằng SSDP                         (mục 1)
  pair       Kết nối + pairing, lưu client_key        (mục 2)
  info       In thông tin TV, danh sách app, id YouTube (mục 3)
  watch      Theo dõi mở/thoát app real-time + media state + cộng dồn thời gian (4,5,8)
  toast      Hiển thị thông báo tuỳ chỉnh             (mục 6)
  enforce    Giống watch + tự thoát YouTube khi hết giờ + khoá mở lại (7)
  usage      In / reset bộ đếm cộng dồn

State (client_key + usage) lưu ở tv_poc_state.json cạnh script.
"""

from __future__ import annotations

import argparse
import asyncio
import json
import logging
import socket
import time
from datetime import date, datetime
from pathlib import Path

from aiowebostv import WebOsClient, WebOsTvError

STATE_FILE = Path(__file__).with_name("tv_poc_state.json")
DEFAULT_IP = "192.168.0.117"
HOME_APP = "com.webos.app.home"


def now_s() -> str:
    return datetime.now().strftime("%H:%M:%S")


def log(msg: str) -> None:
    print(f"[{now_s()}] {msg}", flush=True)


def fmt(sec: float) -> str:
    sec = int(sec)
    return f"{sec // 60:02d}:{sec % 60:02d}"


# ---------------------------------------------------------------- state file
def load_state() -> dict:
    if STATE_FILE.exists():
        return json.loads(STATE_FILE.read_text())
    return {"client_key": None, "usage": {}}


def save_state(st: dict) -> None:
    STATE_FILE.write_text(json.dumps(st, indent=2, ensure_ascii=False))


# ------------------------------------------------------------ 1. discovery
def ssdp_discover(timeout: float = 4.0) -> dict[str, str]:
    """SSDP M-SEARCH; trả về {ip: server/usn}. LG TV trả lời ST webos-second-screen."""
    targets = [
        "urn:lge-com:service:webos-second-screen:1",
        "ssdp:all",
    ]
    found: dict[str, str] = {}
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
    sock.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_TTL, 2)
    sock.settimeout(0.5)
    for st in targets:
        msg = (
            "M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\n"
            f'MAN: "ssdp:discover"\r\nMX: 2\r\nST: {st}\r\n\r\n'
        ).encode()
        sock.sendto(msg, ("239.255.255.250", 1900))
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        try:
            data, (ip, _) = sock.recvfrom(4096)
        except TimeoutError:
            continue
        text = data.decode(errors="replace")
        low = text.lower()
        if "lge" in low or "webos" in low or "lg " in low:
            first = [ln for ln in text.splitlines() if ln.lower().startswith(("server:", "st:"))]
            found[ip] = " | ".join(first)
    sock.close()
    return found


def cmd_discover(args) -> None:
    log("SSDP search 4s ...")
    res = ssdp_discover()
    if not res:
        log("Không thấy TV qua SSDP (TV tắt? multicast bị chặn?). Dùng IP cố định bằng --ip.")
        return
    for ip, info in res.items():
        log(f"TV: {ip}   {info}")


# -------------------------------------------------------------- connection
async def connect(ip: str, st: dict) -> WebOsClient:
    client = WebOsClient(ip, client_key=st.get("client_key"))
    log(f"Connecting {ip} (wss:3001 -> ws:3000 fallback) ...")
    if not st.get("client_key"):
        log(">>> NHÌN TV: bấm 'Yes/Có' trên hộp thoại 'Allow this device?' (chờ tối đa 130s)")
    await client.connect()
    if client.client_key != st.get("client_key"):
        st["client_key"] = client.client_key
        save_state(st)
        log("Pairing OK, đã lưu client_key vào tv_poc_state.json")
    return client


async def cmd_pair(args) -> None:
    st = load_state()
    client = await connect(args.ip, st)
    log(f"Connected. is_registered={client.is_registered()}")
    await client.disconnect()


async def cmd_info(args) -> None:
    st = load_state()
    client = await connect(args.ip, st)
    try:
        info = client.tv_info
        log(f"hello: {json.dumps(info.hello, ensure_ascii=False)}")
        log(f"system: {json.dumps(info.system, ensure_ascii=False)}")
        log(f"software: {json.dumps(info.software, ensure_ascii=False)}")
        s = client.tv_state
        log(f"power_state={s.power_state}  is_on={s.is_on}  current_app={s.current_app_id!r}")
        log(f"media_state={s.media_state}")
        apps = s.apps or {}
        yt = {k: v.get("title") for k, v in apps.items() if "youtube" in (k + str(v.get("title", ""))).lower()}
        log(f"Tổng {len(apps)} app. App khớp 'youtube': {yt or 'KHÔNG TÌM THẤY'}")
        log("5 app đầu: " + ", ".join(f"{k}({v.get('title')})" for k, v in list(apps.items())[:5]))
        log("→ Mở YouTube trên TV rồi chạy lại 'info' để xem current_app khi YouTube chạy.")
    finally:
        await client.disconnect()


# ------------------------------------------------------------- 6. toast
async def cmd_toast(args) -> None:
    st = load_state()
    client = await connect(args.ip, st)
    try:
        res = await client.send_message(args.text)
        log(f"toast response: {res}")
    finally:
        await client.disconnect()


# ---------------------------------------------- 4/5/7/8. watch & enforce
class Tracker:
    """Cộng dồn thời gian YouTube foreground qua nhiều phiên, theo ngày, persist vào file."""

    def __init__(self, st: dict) -> None:
        self.st = st
        self.started: float | None = None  # monotonic lúc bắt đầu phiên hiện tại
        self.started_wall: str | None = None
        self.last_flush = 0.0
        self.committed = 0.0  # giây của phiên hiện tại đã ghi vào day["seconds"] bởi flush

    def _day(self) -> dict:
        return self.st["usage"].setdefault(date.today().isoformat(), {"seconds": 0.0, "sessions": []})

    def _pending(self) -> float:
        """Giây chạy kể từ lần flush gần nhất (chưa nằm trong day["seconds"])."""
        return time.monotonic() - self.started if self.started else 0.0

    def session_elapsed(self) -> float:
        return self.committed + self._pending()

    def today_total(self) -> float:
        return self._day()["seconds"] + self._pending()

    def start(self) -> None:
        if self.started is None:
            self.started = time.monotonic()
            self.started_wall = now_s()
            self.committed = 0.0

    def stop(self, reason: str) -> float:
        if self.started is None:
            return 0.0
        el = self.session_elapsed()
        self._day()["seconds"] += self._pending()
        self._day()["sessions"].append({"start": self.started_wall, "end": now_s(), "secs": round(el, 1), "end_reason": reason})
        self.started = None
        self.committed = 0.0
        save_state(self.st)
        return el

    def flush(self) -> None:
        """Ghi định kỳ để crash không mất số liệu; không làm đổi session_elapsed."""
        if self.started is not None and time.monotonic() - self.last_flush > 10:
            pending = self._pending()
            self._day()["seconds"] += pending
            self.committed += pending
            self.started = time.monotonic()
            self.last_flush = time.monotonic()
            save_state(self.st)


def is_youtube(app_id: str | None) -> bool:
    return bool(app_id) and "youtube" in app_id.lower()


async def run_monitor(args, enforce: bool) -> None:
    st = load_state()
    tracker = Tracker(st)
    blocked_until = 0.0  # monotonic
    warned = False
    closing = False
    prev_app: str | None = None
    prev_media: str | None = None
    client: WebOsClient | None = None

    async def kick(c: WebOsClient, why: str) -> None:
        """Thoát YouTube. Thử system.launcher/close, kiểm tra lại, fallback về Home."""
        nonlocal closing
        closing = True
        try:
            app = c.tv_state.current_app_id or "youtube.leanback.v4"
            log(f"KICK ({why}) method={args.method} app={app}")
            if args.method == "exit":
                try:
                    await c.button("EXIT")
                    log("  button(EXIT) sent")
                except WebOsTvError as e:
                    log(f"  button EXIT FAILED: {e!r}")
            if args.method in ("close", "both"):
                try:
                    log(f"  close_app -> {await c.close_app(app)}")
                except WebOsTvError as e:
                    log(f"  close_app FAILED: {e!r}")
            await asyncio.sleep(2)
            if is_youtube(c.tv_state.current_app_id) or args.method in ("home", "both"):
                log("  còn YouTube / method=home -> launch HOME")
                try:
                    log(f"  launch_app({HOME_APP}) -> {await c.launch_app(HOME_APP)}")
                except WebOsTvError as e:
                    log(f"  launch home FAILED: {e!r}")
            await asyncio.sleep(2)
            log(f"  kết quả: current_app={c.tv_state.current_app_id!r} "
                f"({'ĐÃ THOÁT' if not is_youtube(c.tv_state.current_app_id) else 'VẪN CÒN YOUTUBE'})")
        finally:
            closing = False

    async def on_state(s) -> None:
        nonlocal prev_app, prev_media, warned
        app = s.current_app_id
        if app != prev_app:
            log(f"APP  {prev_app!r} -> {app!r}   (is_on={s.is_on}, screen_on={s.is_screen_on})")
            if is_youtube(app) and not is_youtube(prev_app):
                tracker.start()
                warned = False
                log(f"  ▶ YouTube MỞ. Đã dùng hôm nay: {fmt(tracker.today_total())}")
            elif is_youtube(prev_app) and not is_youtube(app):
                el = tracker.stop("left_youtube")
                log(f"  ■ YouTube THOÁT. Phiên này {fmt(el)}, tổng hôm nay {fmt(tracker.today_total())}")
            prev_app = app
        media = json.dumps(s.media_state, sort_keys=True, ensure_ascii=False)
        if media != prev_media:
            log(f"MEDIA {media}")
            prev_media = media
        # TV tắt khi đang ở YouTube -> chốt phiên
        if not s.is_on and tracker.started is not None:
            el = tracker.stop("tv_off")
            log(f"  ■ TV tắt, chốt phiên {fmt(el)}")

    async def tick() -> None:
        nonlocal blocked_until, warned
        while True:
            await asyncio.sleep(1)
            tracker.flush()
            c = client
            if c is None or not c.is_connected():
                continue
            yt = is_youtube(c.tv_state.current_app_id) and c.tv_state.is_on
            if yt:
                print(f"\r  YouTube: phiên {fmt(tracker.session_elapsed())} | hôm nay {fmt(tracker.today_total())}   ", end="", flush=True)
            if not enforce or not yt or closing:
                continue
            if time.monotonic() < blocked_until:
                print()
                log(f"BLOCKED: đang nghỉ, còn {fmt(blocked_until - time.monotonic())}")
                await _safe(c.send_message(f"Đang nghỉ. Còn {fmt(blocked_until - time.monotonic())}"))
                await kick(c, "reopen during cooldown")
                continue
            sess_left = args.session_limit - tracker.session_elapsed()
            day_left = args.daily_limit - tracker.today_total()
            left = min(sess_left, day_left)
            if left <= args.warn and not warned and left > 0:
                warned = True
                print()
                log(f"WARN: còn {left:.0f}s")
                await _safe(c.send_message(f"Còn {int(left)} giây nữa YouTube sẽ tắt"))
            if left <= 0:
                print()
                which = "daily" if day_left <= 0 else "session"
                tracker.stop(f"limit_{which}")
                blocked_until = time.monotonic() + args.cooldown
                log(f"HẾT GIỜ ({which}). Khoá mở lại {args.cooldown}s")
                await _safe(c.send_message("Hết giờ xem YouTube!"))
                await kick(c, f"limit {which}")

    async def _safe(coro) -> None:
        try:
            await coro
        except Exception as e:  # noqa: BLE001  PoC: log và chạy tiếp
            log(f"  lệnh lỗi: {e!r}")

    tick_task = asyncio.create_task(tick())
    log(f"Mode: {'ENFORCE' if enforce else 'WATCH'}"
        + (f" | phiên≤{args.session_limit}s, ngày≤{args.daily_limit}s, nghỉ {args.cooldown}s, cảnh báo {args.warn}s, method={args.method}" if enforce else ""))
    log(f"Hôm nay đã cộng dồn: {fmt(tracker._day()['seconds'])}. Ctrl+C để dừng.")
    try:
        while True:  # tự reconnect khi TV tắt/mở lại hoặc rớt mạng
            try:
                client = await connect(args.ip, st)
                await client.register_state_update_callback(on_state)
                while client.is_connected():
                    await asyncio.sleep(1)
                log("Mất kết nối TV (TV tắt/standby?). Thử lại sau 5s ...")
            except WebOsTvError as e:
                log(f"Không kết nối được: {e!r}. Thử lại sau 5s ...")
            if tracker.started is not None:
                log(f"  ■ chốt phiên do mất kết nối: {fmt(tracker.stop('disconnect'))}")
            prev_app = None
            await asyncio.sleep(5)
    finally:
        tick_task.cancel()
        tracker.stop("script_exit")
        if client:
            await client.disconnect()


def cmd_usage(args) -> None:
    st = load_state()
    if args.reset:
        st["usage"] = {}
        save_state(st)
        log("Đã reset usage.")
    for d, v in sorted(st["usage"].items()):
        log(f"{d}: {fmt(v['seconds'])}  ({len(v['sessions'])} phiên)")
        for s in v["sessions"]:
            log(f"    {s['start']}→{s['end']}  {s['secs']}s  [{s['end_reason']}]")


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--ip", default=DEFAULT_IP)
    p.add_argument("--debug", action="store_true", help="log chi tiết của aiowebostv")
    sub = p.add_subparsers(dest="cmd", required=True)
    sub.add_parser("discover")
    sub.add_parser("pair")
    sub.add_parser("info")
    t = sub.add_parser("toast")
    t.add_argument("text", nargs="?", default="Xin chào từ MacBook! Test toast OK")
    sub.add_parser("watch")
    e = sub.add_parser("enforce")
    e.add_argument("--session-limit", type=float, default=10, help="giây/lần (test: 10; thật: 600)")
    e.add_argument("--daily-limit", type=float, default=3600, help="giây/ngày (thật: 3600)")
    e.add_argument("--cooldown", type=float, default=30, help="giây khoá mở lại sau khi bị đá")
    e.add_argument("--warn", type=float, default=5, help="báo trước bao nhiêu giây")
    e.add_argument("--method", choices=["close", "home", "both", "exit"], default="close",
                   help="close=system.launcher/close (403 trên TV này); exit=nút EXIT; home=launch Home. Nếu còn YouTube sau đó -> launch Home")
    u = sub.add_parser("usage")
    u.add_argument("--reset", action="store_true")
    args = p.parse_args()
    # watch dùng chung args của enforce -> điền mặc định vô hại
    logging.basicConfig(level=logging.DEBUG if args.debug else logging.WARNING)

    try:
        if args.cmd == "discover":
            cmd_discover(args)
        elif args.cmd == "usage":
            cmd_usage(args)
        elif args.cmd == "pair":
            asyncio.run(cmd_pair(args))
        elif args.cmd == "info":
            asyncio.run(cmd_info(args))
        elif args.cmd == "toast":
            asyncio.run(cmd_toast(args))
        elif args.cmd == "watch":
            asyncio.run(run_monitor(args, enforce=False))
        elif args.cmd == "enforce":
            asyncio.run(run_monitor(args, enforce=True))
    except KeyboardInterrupt:
        print()
        log("Dừng. (usage đã lưu)")
    except WebOsTvError as e:
        log(f"LỖI TV: {e!r}")


if __name__ == "__main__":
    main()
