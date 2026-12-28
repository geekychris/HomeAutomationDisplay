"""The hub: displays connect here, and so does the admin page.

Displays hold a WebSocket to /ws and speak the protocol in
docs/protocol.md: they say hello, get a layout and the live state of every
tile, and send back actions when someone taps. The admin page uses /api/*
to assign entities to displays, and /api/live for live updates.

When the admin side is restricted (as a Home Assistant add-on, where it is
reached through HA's own login), anyone else gets only what a display
needs: /ws, and the virtual display page.
"""
from __future__ import annotations

import asyncio
import datetime as dt
import hashlib
import json
import logging
import socket
import time
from pathlib import Path
from typing import Callable

import aiohttp
from aiohttp import WSMsgType, web

from . import __version__
from . import entities as E
from . import glance as G
from . import recent as R
from . import calendars as C
from . import todos as T
from . import firmware as F
from . import messages as M
from . import scenes as S
from . import videos as V
from . import vault as VT
from . import widgets as W
from .backends.base import Backend
from .registry import ConfigError, Registry

log = logging.getLogger(__name__)

PROTO = 7
GLANCE_DELAY = 2.0     # seconds: a burst of state changes makes one glance refresh
# Alerts (docs/alerts.md): the display's built-in sounds, and limits.
SOUNDS = ("chime", "doorbell", "alarm", "timer", "none")
MAX_ALERT_TITLE = 31
MAX_ALERT_TEXT = 127
AUDIO_KEEP_S = 15 * 60          # how long the hub keeps speech for displays to fetch
AUDIO_KEEP_N = 20
FORECAST_EVERY = 30 * 60        # seconds between forecast refreshes
REFRESH_TICK = 30               # how often the refresher looks for graphs that are due
STATIC = Path(__file__).parent / "static"
# Open to everyone even when the admin side is restricted: displays need
# these (/fw/ is where they download firmware).
PUBLIC_PATHS = {"/ws", "/virtual"}
PUBLIC_PREFIXES = ("/static/", "/fw/", "/audio/", "/stream/", "/video/")
# The radio: streams converted for displays (ffmpeg), mono 32 kHz.
STREAM_RATE = 32000
MAX_RADIO = 16
# Video (videos.py): how many played-by-request URLs the hub remembers, so
# a display can still fetch the one it was just sent.
MAX_LIVE_VIDEOS = 64
# Messages (docs/messages.md): how many a display's list holds, and how
# many unacknowledged popups it gets again when it reconnects.
MSGS_TO_DISPLAY = 20
MSGS_MAX_BYTES = 7000           # the display reads messages of up to 8 KB
REPOP = 3
EXPIRE_TICK = 10
RULES_EVERY = 30
CAL_TO_DISPLAY = 24
CAL_EVERY = 300
TODO_TO_DISPLAY = 30            # items a display takes unless its hello says ("tdi")
TODO_MSG_BYTES = 8192           # largest message a display takes unless its hello says ("mm")
TODO_EVERY = 300
MAX_SIGNS = 4
# Reasons a display gives for its last start that mean it crashed or hung.
CRASHES = {"panic": "a crash", "task_wdt": "a hang (watchdog)", "int_wdt": "a hang (watchdog)",
           "wdt": "a hang (watchdog)", "brownout": "a power dip (brownout)"}


def posix_tz(name: str | None) -> str | None:
    """Europe/London -> GMT0BST,M3.5.0/1,M10.5.0: the rule at the end of the
    zone's compiled file, which is the form the displays understand."""
    if not name or ".." in name:
        return None
    try:
        import importlib.resources
        data = importlib.resources.files("tzdata.zoneinfo").joinpath(*name.split("/")).read_bytes()
    except Exception:
        try:
            data = Path("/usr/share/zoneinfo", name).read_bytes()
        except OSError:
            return None
    if not data.startswith(b"TZif"):
        return None
    tail = data.rstrip(b"\n").rsplit(b"\n", 1)[-1].decode("ascii", "replace")
    return tail or None



def _int_in(v, default: int, lo: int, hi: int) -> int:
    """v if it is a whole number from lo to hi, else default."""
    return v if isinstance(v, int) and not isinstance(v, bool) and lo <= v <= hi else default

class DisplaySession:
    """One connected display. Messages go out through a queue so they leave
    in order, whichever task queued them."""

    def __init__(self, display_id: str, ws: web.WebSocketResponse, hello: dict) -> None:
        self.id = display_id
        self.ws = ws
        self.hello = hello
        self.since = time.time()
        self.active = None              # the scene last reported as on, or None
        try:
            self.proto = int(hello.get("proto") or 1)
        except (TypeError, ValueError):
            self.proto = 1
        self.points = W.points_for(hello.get("w") if isinstance(hello.get("w"), int) else None)
        # How many to-do items a tile holds, and the largest message it takes
        # (firmware before 0.12.11 says neither: 30 and 8 KB).
        self.todo_items = _int_in(hello.get("tdi"), TODO_TO_DISPLAY, 1, 200)
        self.max_msg = _int_in(hello.get("mm"), TODO_MSG_BYTES, 2048, 65536)
        self.due: dict[tuple, float] = {}   # graph/forecast -> when to send it again
        self.ota: dict | None = None        # the last update progress it reported
        self.glance_sent: str | None = None # the glance message last sent (glance.py), as JSON
        self.glance_due = None              # a pending glance refresh (asyncio TimerHandle)
        self._queue: asyncio.Queue = asyncio.Queue(maxsize=256)
        self._writer = asyncio.create_task(self._write())

    def send(self, msg: dict) -> None:
        try:
            self._queue.put_nowait(msg)
        except asyncio.QueueFull:
            log.warning("%s is not keeping up; dropping a message", self.id)

    async def _write(self) -> None:
        while True:
            msg = await self._queue.get()
            try:
                await self.ws.send_str(json.dumps(msg, separators=(",", ":"), ensure_ascii=False))
            except (ConnectionResetError, RuntimeError):
                return

    def close(self) -> None:
        self._writer.cancel()


class Hub:
    def __init__(self, backend: Backend, registry: Registry,
                 admin_allowed: Callable[[str | None], bool] | None = None,
                 firmware: F.Firmware | None = None, auto_update: bool = False,
                 fetch_firmware: bool = False, radio: list[dict] | None = None,
                 messages: M.Messages | None = None, mqtt=None,
                 calendars: C.Calendars | None = None, todos: T.Todos | None = None,
                 vault: VT.Vault | None = None, recent: R.Usage | None = None) -> None:
        self.backend = backend
        self.recent = recent or R.Usage(None)   # what each display uses, for its Recent page
        self.vault = vault                  # the video vault, if one is set (vault.py)
        self._vault_videos: list[dict] = []
        self._vault_error = ""
        self.messages = messages or M.Messages(None)
        self.calendars = calendars or C.Calendars(None)
        self.calendars.tz_name = backend.time_zone
        self.todos = todos or T.Todos(None)
        self.todos.tz_name = backend.time_zone
        self._signs_sent: dict[str, str] = {}      # display -> the signs message last sent
        feeds = getattr(backend, "feeds", None)
        if feeds is not None:                       # pushed calendars are entities too
            for eid in self.calendars.pushed:
                feeds.put_state(self.calendars.pushed_state(eid), notify=False)
            for eid in self.todos.pushed:
                feeds.put_state(self.todos.pushed_state(eid), notify=False)
        self.mqtt = mqtt
        if mqtt:
            mqtt.hub = self
        self.registry = registry
        self.firmware = firmware
        self.auto_update = auto_update
        self.fetch_firmware = fetch_firmware
        # None: anyone may use the admin page. Otherwise called with the
        # client's address.
        self.admin_allowed = admin_allowed
        self.sessions: dict[str, DisplaySession] = {}
        self.admins: set[web.WebSocketResponse] = set()
        self._rev = 0
        self._scenes_on: set[str] = set()   # which scenes are on, as the admin page last heard
        self._cache: dict[tuple, tuple[float, dict]] = {}   # hist / fc messages -> (until, msg)
        self._audio: dict[str, tuple[float, bytes]] = {}    # speech id -> (made, WAV)
        # Radio stations ({"name", "url"}), and URLs played by request: id -> url.
        # Radio stations: the admin page's list once edited, else the options.
        self._radio_options = [r for r in (radio or []) if r.get("url")][:MAX_RADIO]
        self._streams: dict[str, str] = {}      # URLs played by request: id -> url
        self._sent_b: dict[str, int] = {}       # the brightness last sent to each display
        # Videos sent to displays: stream id -> {"url", "start", "loop", "name"}.
        self._live_videos: dict[str, dict] = {}
        self._video_entities: set[str] = set()
        self._sync_video_entities(notify=False)
        backend.subscribe(self._on_state)
        backend.subscribe_alerts(lambda data: asyncio.ensure_future(self._house_event(data)))

    # ------------------------------------------------------------ messages to displays

    @property
    def radio(self) -> list[dict]:
        stations = self.registry.radio()
        return stations if stations is not None else self._radio_options

    # ------------------------------------------------------------ the screen

    def brightness(self, display_id: str) -> int:
        """How bright a display should be while in use: following its light
        sensor if it has one (dark room: the night level or dim, bright room:
        its brightness, on a log scale like the eye), else its night level
        after sunset, else its brightness."""
        scr = self.registry.settings(display_id)["screen"]
        bright = scr["bright"]
        low = scr["night"] if scr["night"] is not None else max(scr["dim"], 10)
        if scr["lux"]:
            e = self.backend.get(scr["lux"])
            try:
                lux = max(0.0, float(e.state)) if e else None
            except ValueError:
                lux = None
            if lux is not None:
                import math
                frac = min(1.0, math.log10(lux + 1) / math.log10(301))
                return round(low + (bright - low) * frac)
        if scr["night"] is not None:
            sun = self.backend.get("sun.sun")
            if sun and sun.state == "below_horizon":
                return scr["night"]
        return bright

    def screen_msg(self, display_id: str) -> dict:
        scr = self.registry.settings(display_id)["screen"]
        b = self.brightness(display_id)
        self._sent_b[display_id] = b
        return {"b": b, "dim": scr["dim"], "idle": scr["idle_min"] * 60}

    def _screen_follow(self, e: E.EntityState) -> None:
        """A light sensor, the sun or a motion sensor changed: brighten,
        dim or wake the displays that follow it."""
        for s in list(self.sessions.values()):
            if s.proto < 3:
                continue
            scr = self.registry.settings(s.id)["screen"]
            if e.entity_id == scr["motion"] and e.state == "on":
                s.send({"t": "wake"})
            if e.entity_id in (scr["lux"], "sun.sun"):
                b = self.brightness(s.id)
                if abs(b - self._sent_b.get(s.id, -100)) >= 3:
                    self._sent_b[s.id] = b
                    s.send({"t": "scr", "b": b})

    def quiet_volume(self, display_id: str) -> int | None:
        """The most an alert may use on this display now, in its quiet hours."""
        q = self.registry.settings(display_id)["quiet"]
        if not q:
            return None
        from datetime import datetime
        try:
            from zoneinfo import ZoneInfo
            now = datetime.now(ZoneInfo(self.backend.time_zone())) if self.backend.time_zone() else datetime.now()
        except Exception:
            now = datetime.now()
        t = now.hour * 60 + now.minute
        a = int(q["from"][:-3]) * 60 + int(q["from"][-2:])
        b = int(q["to"][:-3]) * 60 + int(q["to"][-2:])
        inside = a <= t < b if a <= b else (t >= a or t < b)     # across midnight
        return q["volume"] if inside else None

    def _layout_pages(self, display_id: str, proto: int) -> list[dict]:
        d = self.registry.get(display_id) or {}
        s = self.sessions.get(display_id)
        speaker = bool(s and s.hello.get("aud"))
        video = bool(s and s.hello.get("vid"))
        pages = []
        for p in d.get("pages", []):
            # A speaker tile only where there is a speaker; a video tile only
            # where video plays.
            tiles = [t for t in (E.tile_def(c["entity"], self.backend.get(c["entity"]), c, proto)
                                 for c in p["tiles"])
                     if t and (t["k"] != "speaker" or speaker) and (t["k"] != "video" or video)]
            pages.append({"n": E.clip(p["name"], E.MAX_PAGE_NAME), "tiles": tiles})
        self._add_recent_page(display_id, pages, proto)
        return pages

    # ------------------------------------------------------------ the Recent page

    RICH = ("graph", "gauge", "weather", "media")

    def _recent_allowed(self, display_id: str) -> list[str]:
        """The entities a display's Recent page may show: its own, in page order."""
        seen: dict[str, None] = {}
        for c in self.registry.tiles(display_id):
            if not c["entity"].startswith("tool."):
                seen.setdefault(c["entity"], None)
        return list(seen)

    def _recent_size(self, display_id: str) -> int:
        d = self.registry.get(display_id) or {}
        return R.page_size(self.registry.settings(display_id)["recent"]["n"], E.is_large(d.get("info")))

    def _add_recent_page(self, display_id: str, pages: list[dict], proto: int) -> None:
        """Put the Recent page in, if it is on and there is room: copies of
        the display's tiles people use most there ("rc": 1 marks the page)."""
        cfg = self.registry.settings(display_id)["recent"]
        if not cfg["on"] or not pages:
            return
        if len(pages) >= (E.MAX_PAGES + 1 if proto >= R.MIN_PROTO else E.MAX_PAGES):
            return
        d = self.registry.get(display_id) or {}
        per_page, total = E.tile_limits(d.get("info"))
        room = min(self._recent_size(display_id), per_page, total - sum(len(p["tiles"]) for p in pages))
        rich = sum(1 for p in pages for t in p["tiles"] if t.get("k") in self.RICH)
        first: dict[str, dict] = {}
        for p in pages:
            for t in p["tiles"]:
                first.setdefault(t["e"], t)
        tiles = []
        for e in self.recent.shown(display_id):
            t = first.get(e)
            if not t or len(tiles) >= room:
                continue
            if t.get("k") in self.RICH:
                if rich >= E.MAX_RICH_TILES:
                    continue
                rich += 1
            tiles.append(dict(t))
        pages.insert(min(cfg["at"], len(pages)), {"n": E.clip(cfg["name"], E.MAX_PAGE_NAME), "tiles": tiles, "rc": 1})

    def recent_tick(self, now: float | None = None) -> None:
        """Change displays' Recent pages that are due (recent.py), and save."""
        for display_id, s in list(self.sessions.items()):
            if not self.registry.settings(display_id)["recent"]["on"]:
                continue
            if self.recent.update(display_id, self._recent_allowed(display_id), self._recent_size(display_id), now):
                log.info("%s: Recent page now %s", display_id, ", ".join(self.recent.shown(display_id)) or "empty")
                self.push_layout(display_id)
                self._admin_displays()
        self.recent.save()

    def layout_msg(self, display_id: str, proto: int = PROTO) -> dict:
        d = self.registry.get(display_id) or {}
        s = self.sessions.get(display_id)
        speaker = bool(s and s.hello.get("aud"))
        self._rev += 1
        pages = self._layout_pages(display_id, proto)
        title = d.get("name") or d.get("info", {}).get("name") or display_id
        msg = {"t": "layout", "rev": self._rev, "title": E.clip(title, E.MAX_NAME), "pages": pages}
        if not any(p["tiles"] for p in pages):
            msg["pages"] = []
            msg["msg"] = f"Not set up yet.\nOpen the hub and add tiles to\n{display_id}"
        if proto >= 3:
            msg["scr"] = self.screen_msg(display_id)
        tz = posix_tz(self.backend.time_zone())
        if tz:
            msg["tz"] = tz
        if proto >= 7:
            # The ready-made signs, for the Signs tile's panel.
            msg["sp"] = [{"k": p["key"], "n": p["label"], "bg": int(M.STYLES[p["style"]]["bg"][1:], 16),
                          "ac": int(M.STYLES[p["style"]]["accent"][1:], 16)} for p in self.messages.presets]
        if proto >= 10:
            msg["sh"] = 1      # the Signs panel may put a sign on this display only
        if speaker and self.radio:
            msg["radio"] = [{"n": E.clip(r.get("name") or f"Station {i + 1}", 23), "p": f"/stream/{i}.wav"}
                            for i, r in enumerate(self.radio)]
        strip = self.registry.display_scenes(display_id)
        if strip:
            msg["scenes"] = [{"id": sid, "n": E.clip(sc["name"], S.MAX_SCENE_NAME), "lk": bool(sc.get("locked"))}
                             for sid, sc in strip]
        return msg

    def _active_scene(self, display_id: str) -> str | None:
        """The first scene on the display's strip that is on."""
        states = self.backend.states()
        return next((sid for sid, sc in self.registry.display_scenes(display_id) if S.is_on(sc, states)), None)

    def _send_active(self, s: DisplaySession, force: bool = False) -> None:
        active = self._active_scene(s.id)
        if force or active != s.active:
            s.active = active
            s.send({"t": "active", "s": active or ""})

    def push_layout(self, display_id: str) -> None:
        s = self.sessions.get(display_id)
        if not s:
            return
        s.send(self.layout_msg(display_id, s.proto))
        for c in self.registry.tiles(display_id):
            s.send(E.state_msg(c["entity"], self.backend.get(c["entity"]), c))
        if self.registry.display_scenes(display_id):
            self._send_active(s, force=True)
        self.send_glance(s, force=True)
        s.due.clear()
        try:
            asyncio.get_running_loop().create_task(self.send_extras(s))
        except RuntimeError:            # no event loop (a test calling this directly)
            pass

    # ------------------------------------------------------------ the glance screen

    def glance_msg(self, display_id: str, info: dict | None = None) -> dict:
        info = info or (self.registry.get(display_id) or {}).get("info") or {}
        s = self.sessions.get(display_id)
        index: dict[str, int] = {}          # each entity's first tile, as the display counts them
        flat = [(t, p.get("rc")) for p in self._layout_pages(display_id, s.proto if s else G.MIN_PROTO)
                for t in p["tiles"]]
        for i, (t, rc) in enumerate(flat):       # its own page's tile, not the Recent page's copy
            if not rc:
                index.setdefault(t["e"], i)
        return G.message(self.registry.tiles(display_id), self.backend.get,
                         self.registry.settings(display_id)["glance"], info, index)

    def send_glance(self, s: DisplaySession, force: bool = False) -> None:
        """Send a display its glance pages, if it takes them and they changed."""
        if s.proto < G.MIN_PROTO:
            return
        msg = self.glance_msg(s.id, s.hello)
        text = json.dumps(msg, sort_keys=True)
        if not force and text == s.glance_sent:
            return
        if s.glance_sent is None and not msg["on"] and not force:
            return
        s.glance_sent = text
        s.send(msg)

    def _glance_soon(self, s: DisplaySession) -> None:
        """A shown entity changed: refresh the glance in a moment, once for a burst of changes."""
        if s.glance_due is not None or s.proto < G.MIN_PROTO:
            return
        if not self.registry.settings(s.id)["glance"]["on"]:
            return
        try:
            loop = asyncio.get_running_loop()
        except RuntimeError:            # a test calling this directly
            self.send_glance(s)
            return

        def run():
            s.glance_due = None
            if self.sessions.get(s.id) is s:
                self.send_glance(s)
        s.glance_due = loop.call_later(GLANCE_DELAY, run)

    # ------------------------------------------------------------ graphs and forecasts

    async def _cached(self, key: tuple, ttl: float, make) -> dict | None:
        now = time.time()
        hit = self._cache.get(key)
        if hit and hit[0] > now:
            return hit[1]
        try:
            msg = await make()
        except Exception as err:        # HA busy or gone: try again next time
            log.warning("could not get %s: %s", key, err)
            return None
        self._cache[key] = (now + ttl, msg)
        return msg

    async def hist_msg(self, entity_id: str, hours: int, n: int) -> dict | None:
        bucket = hours * 3600 / n

        async def make():
            end = time.time()
            start = end - hours * 3600
            samples = await self.backend.history(entity_id, start, end)
            e = self.backend.get(entity_id)
            a = e.attributes if e else {}
            prec = a.get("suggested_display_precision")
            if prec is None:
                prec = E.DEFAULT_PRECISION.get(a.get("device_class"), 1)
            return W.hist_msg(entity_id, hours, W.resample(samples, start, end, n), int(prec))
        return await self._cached(("hist", entity_id, hours, n), min(60.0, bucket), make)

    async def fc_msg(self, entity_id: str) -> dict | None:
        async def make():
            return W.forecast_msg(entity_id, await self.backend.forecast(entity_id))
        return await self._cached(("fc", entity_id), FORECAST_EVERY / 2, make)

    async def send_extras(self, s: DisplaySession, only_due: bool = False) -> None:
        """Send a display what its graph and weather tiles need beyond the
        state: the history points and the forecast. Graphs again each time
        a new point is due, forecasts every half hour."""
        if s.proto < 2:
            return
        now = time.time()
        for c in self.registry.tiles(s.id):
            eid = c["entity"]
            kind = E.drawn_kind(eid, c)
            if kind == "graph":
                hours = int(c.get("hours") or W.DEFAULT_HOURS)
                key, every = ("hist", eid, hours), max(60.0, hours * 3600 / s.points)
                make = lambda: self.hist_msg(eid, hours, s.points)
            elif kind == "weather":
                key, every, make = ("fc", eid), FORECAST_EVERY, lambda: self.fc_msg(eid)
            elif kind == "calendar":
                if s.proto < 5:
                    continue
                key, every, make = ("cal", eid), CAL_EVERY, (lambda c=c: self.cal_msg(c))
            elif kind == "todo":
                if s.proto < 8:
                    continue
                key, every, make = ("todo", E.todo_key(c)), TODO_EVERY, (lambda c=c: self.todo_msg(c, s.todo_items, s.max_msg))
            else:
                continue
            if only_due and s.due.get(key, 0) > now:
                continue
            s.due[key] = now + every
            msg = await make()
            if msg and self.sessions.get(s.id) is s:
                s.send(msg)

    async def refresh_forever(self) -> None:
        while True:
            await asyncio.sleep(REFRESH_TICK)
            try:
                self.recent_tick()
            except Exception:
                log.exception("Recent pages")
            for s in list(self.sessions.values()):
                try:
                    await self.send_extras(s, only_due=True)
                except Exception:
                    log.exception("refreshing %s failed", s.id)

    def _on_state(self, e: E.EntityState) -> None:
        self._screen_follow(e)
        if e.entity_id.startswith("calendar.") and e.entity_id not in self.calendars.pushed:
            self.refresh_calendar(e.entity_id)       # an event started or ended, or the calendar changed
        if e.entity_id.startswith("todo.") and e.entity_id not in self.todos.pushed:
            self.refresh_todo(e.entity_id)           # Home Assistant's count of open items changed
        for s in list(self.sessions.values()):
            shown = False
            for c in self.registry.tiles(s.id):
                if c["entity"] == e.entity_id:
                    s.send(E.state_msg(e.entity_id, e, c))
                    shown = True
            if shown:
                self._glance_soon(s)
            if any(e.entity_id in sc.get("entities", {}) for _, sc in self.registry.display_scenes(s.id)):
                self._send_active(s)
        self._admin_broadcast({"t": "entity", "entity": e.as_dict()})
        if any(e.entity_id in sc.get("entities", {}) for sc in self.registry.scenes().values()):
            self._admin_scenes(only_if_changed=True)

    async def act(self, entity_id: str, action: str, value=None) -> None:
        domain, service, data = E.action_to_service(entity_id, self.backend.get(entity_id), action, value)
        await self.backend.call_service(domain, service, data)

    async def apply_scene(self, scene_id: str) -> list[str]:
        sc = self.registry.scene(scene_id)
        if not sc:
            raise S.SceneError(f"no scene {scene_id}")
        log.info("applying scene %s (%s)", sc["name"], scene_id)
        return await S.apply(sc, self.backend.states(), self.act)

    def capture_scene(self, scene_id: str, entity_ids=None) -> list[str]:
        """Set a scene to how its entities (or `entity_ids`) are now. Entities
        that are unavailable keep their old values. Returns those skipped."""
        sc = self.registry.scene(scene_id)
        if not sc:
            raise S.SceneError(f"no scene {scene_id}")
        ids = list(entity_ids) if entity_ids is not None else list(sc.get("entities", {}))
        values, skipped = {}, []
        for eid in ids:
            v = S.capture(eid, self.backend.get(eid))
            if v is None:
                skipped.append(eid)
                if eid in sc.get("entities", {}):
                    values[eid] = sc["entities"][eid]
            else:
                values[eid] = v
        self.registry.set_scene_values(scene_id, values)
        self.scenes_changed()
        return skipped

    def scenes_changed(self, displays=None) -> None:
        """After scenes were edited: new layouts for displays showing them
        (names, locks, which is on) and a fresh list for the admin page."""
        for display_id in (displays if displays is not None else list(self.sessions)):
            if display_id in self.sessions:
                self.push_layout(display_id)
        self._admin_scenes()
        self._admin_displays()

    def identify(self, display_id: str, seconds: int = 10) -> bool:
        s = self.sessions.get(display_id)
        if s:
            s.send({"t": "identify", "s": seconds})
        return bool(s)

    # ------------------------------------------------------------ the display socket

    async def display_ws(self, request: web.Request) -> web.WebSocketResponse:
        ws = web.WebSocketResponse(heartbeat=30, max_msg_size=4096)
        await ws.prepare(request)
        try:
            first = await ws.receive(timeout=10)
        except asyncio.TimeoutError:
            await ws.close(message=b"no hello")
            return ws
        try:
            hello = json.loads(first.data) if first.type == WSMsgType.TEXT else {}
        except ValueError:
            hello = {}
        display_id = hello.get("id") if hello.get("t") == "hello" else None
        try:
            if not isinstance(display_id, str):
                raise ConfigError("expected hello")
            hello["ip"] = hello.get("ip") or request.remote
            self.registry.seen(display_id, hello)
        except ConfigError as err:
            await ws.send_json({"t": "error", "msg": str(err)})
            await ws.close()
            return ws

        old = self.sessions.pop(display_id, None)
        if old:
            old.close()
            await old.ws.close(message=b"replaced by a newer connection")
        session = DisplaySession(display_id, ws, hello)
        self.sessions[display_id] = session
        log.info("display %s connected from %s (fw %s)", display_id, hello["ip"], hello.get("fw"))
        if hello.get("rst") in CRASHES:
            log.warning("display %s restarted after %s (%s), %ss ago", display_id,
                        CRASHES[hello["rst"]], hello["rst"], hello.get("up", "?"))
        if hello.get("rb"):
            log.warning("display %s: firmware %s did not work there and was rolled back to %s",
                        display_id, hello["rb"], hello.get("fw"))
        self.push_layout(display_id)
        self.send_messages(session, popups=True)
        self._signs_sent.pop(display_id, None)
        self.push_signs()
        if self.mqtt:
            asyncio.ensure_future(self.mqtt.announce())
        if self.auto_update:
            self.start_update(display_id)
        self._admin_displays()
        try:
            async for msg in ws:
                if msg.type != WSMsgType.TEXT:
                    continue
                try:
                    m = json.loads(msg.data)
                except ValueError:
                    continue
                await self._from_display(session, m)
        finally:
            session.close()
            if self.sessions.get(display_id) is session:
                del self.sessions[display_id]
                log.info("display %s disconnected", display_id)
                self._admin_displays()
        return ws

    async def _from_display(self, s: DisplaySession, m: dict) -> None:
        t = m.get("t")
        if t == "act":
            entity_id = m.get("e")
            # A display can only drive what is on it.
            if entity_id not in {c["entity"] for c in self.registry.tiles(s.id)}:
                s.send({"t": "error", "msg": f"{entity_id} is not on this display"})
                return
            self.recent.record(s.id, entity_id)
            if isinstance(entity_id, str) and entity_id.startswith(V.DOMAIN + "."):
                # A video tile: play it here.
                try:
                    self.video({"display": s.id, "video": entity_id})
                except ConfigError as err:
                    s.send({"t": "error", "msg": E.clip(str(err), 80)})
                return
            try:
                await self.act(entity_id, m.get("a"), m.get("v"))
            except Exception as err:      # backend or mapping: tell the display, undo its guess
                log.warning("%s: %s %s failed: %s", s.id, entity_id, m.get("a"), err)
                s.send({"t": "error", "msg": E.clip(str(err), 80)})
                cfg = next(c for c in self.registry.tiles(s.id) if c["entity"] == entity_id)
                s.send(E.state_msg(entity_id, self.backend.get(entity_id), cfg))
        elif t == "todo":
            await self._todo_from_display(s, m)
        elif t in ("scene", "scene_save"):
            scene_id = m.get("s")
            strip = dict(self.registry.display_scenes(s.id))
            # A display can only use the scenes on its strip.
            if scene_id not in strip:
                s.send({"t": "error", "msg": "that scene is not on this display"})
                return
            name = strip[scene_id]["name"]
            if t == "scene":
                failed = await self.apply_scene(scene_id)
                if failed:
                    s.send({"t": "error", "msg": E.clip(f"{name}: {len(failed)} did not change. {failed[0]}", 80)})
                # The display guessed this scene is now on; correct it if that is wrong.
                self._send_active(s, force=bool(failed))
            elif strip[scene_id].get("locked"):
                s.send({"t": "error", "msg": E.clip(f"{name} is locked; change it in the hub", 80)})
            else:
                skipped = self.capture_scene(scene_id)
                log.info("%s saved scene %s", s.id, name)
                note = f"Saved {name}" + (f" ({len(skipped)} unavailable, kept)" if skipped else "")
                s.send({"t": "note", "msg": E.clip(note, 80)})
        elif t == "ota":
            st = m.get("st")
            s.ota = {"st": st, "pct": m.get("pct"), "msg": m.get("msg"), "at": time.time()}
            if st == "fail":
                log.warning("display %s: update failed: %s", s.id, m.get("msg"))
            elif st == "ok":
                log.info("display %s: update written, restarting", s.id)
            self._admin_displays()
        elif t == "ack":
            mid = str(m.get("id") or "")
            msg = self.messages.get(mid)
            if msg and self._is_for(s.id, msg["displays"]):
                self.ack_message(mid, by=self.display_names().get(s.id, s.id))
        elif t == "del":
            # Remove a message (everywhere), or "acked": the acknowledged
            # ones this display shows.
            mid = str(m.get("id") or "")
            if mid == "acked":
                for msg in [x for x in self.messages.all() if x["acked"] and self._is_for(s.id, x["displays"])]:
                    self.clear_messages(msg["id"])
            else:
                msg = self.messages.get(mid)
                if msg and self._is_for(s.id, msg["displays"]):
                    self.clear_messages(mid)
        elif t == "sign":
            # From a display's Signs panel: a ready-made sign (or, from 0.10.1
            # firmware, a style), on every display, or with "here" on that one.
            style, key = str(m.get("style") or ""), str(m.get("preset") or "")
            try:
                minutes = int(m.get("minutes") or 0)
            except (TypeError, ValueError):
                minutes = -1
            known = self.messages.preset(key) if key else style in M.STYLES
            if not known or not 0 <= minutes <= 24 * 60:
                s.send({"t": "error", "msg": "not a sign this hub knows"})
                return
            who = self.display_names().get(s.id, s.id)
            if key:
                data = {"preset": key, "source": who}
            else:
                data = {"type": "sign", "id": f"quick-{style}", "style": style,
                        "text": "until {until}", "source": who}
            if m.get("here"):
                # This display only (protocol 10): its own sign, which a newer
                # one from here replaces, and which leaves the others alone.
                data["id"] = f"here-{s.id}"[:23]
                data["displays"] = [s.id]
            if minutes:
                data["minutes"] = minutes
            try:
                await self.post_message(data, source=who)
            except ConfigError as err:
                s.send({"t": "error", "msg": E.clip(str(err), 80)})
        elif t == "glance":
            # The glance screen's turn button: seconds a page, 0 to stay on one.
            try:
                self.registry.set_settings(s.id, {"glance": {**self.registry.settings(s.id)["glance"],
                                                             "s": int(m.get("s"))}})
            except (TypeError, ValueError):
                s.send({"t": "error", "msg": "bad glance time"})
                return
            self.send_glance(s)
            self._admin_displays()
        elif t == "vid":
            await self._video_report(s, m)
        elif t == "say":
            # The speaker panel's test: speak it back on that display.
            text = E.clip(str(m.get("msg") or ""), MAX_ALERT_TEXT)
            if text:
                await self.alert({"display": s.id, "message": text, "sound": "none", "seconds": 5})
        elif t == "ping":
            s.send({"t": "pong"})

    # ------------------------------------------------------------ alerts

    def alert_targets(self, which) -> list[DisplaySession]:
        """Connected displays an alert is for: an id, a display's name (any
        case), a list of those, or nothing / "all" for every display."""
        return [s for display_id, s in self.sessions.items() if self._is_for(display_id, which)]

    def _is_for(self, display_id: str, which) -> bool:
        """Whether `which` (an id, a name, a list of those, or None/"all")
        means this display."""
        if which in (None, "", "all") or which == ["all"]:
            return True
        wanted = {str(w).strip().casefold() for w in (which if isinstance(which, list) else [which])}
        d = self.registry.get(display_id) or {}
        names = {display_id.casefold(), (d.get("name") or "").casefold(),
                 (d.get("info", {}).get("name") or "").casefold()} - {""}
        return bool(names & wanted)

    def display_names(self) -> dict[str, str]:
        """Every known display: id -> the name people know it by."""
        return {i: d.get("name") or d.get("info", {}).get("name") or i
                for i, d in sorted(self.registry.displays().items())}

    async def alert(self, data: dict) -> dict:
        """Alert displays: a banner, a sound, and speech on displays with a
        speaker. Raises ConfigError for a bad request."""
        targets = self.alert_targets(data.get("display", data.get("displays")))
        sound = str(data.get("sound") or ("none" if data.get("message") else "chime")).lower()
        if sound not in SOUNDS:
            raise ConfigError(f"no sound {sound!r}: use one of {', '.join(SOUNDS)}")
        text = str(data.get("message") or "")
        title = str(data.get("title") or {"doorbell": "Doorbell", "alarm": "Alarm", "timer": "Timer"}.get(sound, ""))
        try:
            vol = max(0, min(100, int(data.get("volume", 100))))
            seconds = max(3, min(600, int(data.get("seconds", 15))))
        except (TypeError, ValueError):
            raise ConfigError("volume and seconds must be whole numbers") from None
        speak = data.get("speak", True) not in (False, "false", "no", 0)
        path = None
        if text and speak and any(s.hello.get("aud") for s in targets):
            path = await self._speech(text, data.get("engine"))
        msg = {"t": "alert", "snd": "" if sound == "none" else sound, "vol": vol,
               "ttl": E.clip(title, MAX_ALERT_TITLE), "msg": E.clip(text, MAX_ALERT_TEXT), "s": seconds}
        for s in targets:
            m = {**msg, "path": path} if path and s.hello.get("aud") else dict(msg)
            quiet = self.quiet_volume(s.id)
            if quiet is not None:
                m["vol"] = min(m["vol"], quiet)
            s.send(m)
        log.info("alert %s%s to %s", sound, f" {text!r}" if text else "",
                 ", ".join(s.id for s in targets) or "no display")
        return {"displays": [s.id for s in targets], "speech": bool(path)}

    async def _house_event(self, data: dict) -> None:
        """An event from the house: had_alert, had_message, had_play, had_stop,
        had_timer, had_video or had_video_stop."""
        kind = data.pop("_event", "had_alert")
        try:
            if kind == "had_message":
                await self.post_message(data, source="automation")
            elif kind == "had_timer":
                self.timer(data)
            elif kind == "had_play":
                self.play(data)
            elif kind == "had_stop":
                self.stop(data)
            elif kind == "had_video":
                self.video(data)
            elif kind == "had_video_stop":
                self.video_stop(data)
            else:
                await self.alert(data)
        except ConfigError as err:
            log.warning("%s event: %s", kind, err)

    # ------------------------------------------------------------ calendars and signs

    def _tz(self):
        return self.calendars.tz

    def _cal_entities(self, c: dict) -> list[str]:
        return [c["entity"]] + [x for x in c.get("also", []) if x != c["entity"]]

    async def cal_msg(self, c: dict) -> dict:
        """A calendar tile's events: today (from midnight) and the days after,
        newest last, at most CAL_TO_DISPLAY. c is the tile index of each
        event's calendar in the tile (its colour on the display)."""
        tz = self._tz()
        now = time.time()
        start = C.midnight(now, tz)
        days = int(c.get("days") or 1)
        end = start + days * 86400
        evs = []
        for i, eid in enumerate(self._cal_entities(c)):
            for ev in await self.calendars.events(self.backend, eid, start, end):
                evs.append({**ev, "ci": i})
        evs.sort(key=lambda e: (e["s"], not e["allday"]))
        # Keep what is on now and next, dropping finished ones first if there are too many.
        while len(evs) > CAL_TO_DISPLAY:
            done = next((i for i, e in enumerate(evs) if e["e"] <= now), None)
            evs.pop(done if done is not None else len(evs) - 1)
        names = []
        for eid in self._cal_entities(c):
            e = self.backend.get(eid)
            names.append(E.clip(e.name if e else eid.split(".", 1)[1], 23))
        return {"t": "cal", "e": c["entity"], "cn": names,
                "l": [{"s": int(e["s"]), "e": int(e["e"]), "t": e["t"], "l": e["loc"], "c": e["ci"],
                       "a": int(e["allday"])} for e in evs]}

    def refresh_calendar(self, entity_id: str) -> None:
        """A calendar changed: send it again to the displays showing it."""
        self.calendars.invalidate(entity_id)
        for s in list(self.sessions.values()):
            if s.proto < 5:
                continue
            for c in self.registry.tiles(s.id):
                if E.drawn_kind(c["entity"], c) == "calendar" and entity_id in self._cal_entities(c):
                    s.due.pop(("cal", c["entity"]), None)
                    async def send(s=s, c=c):
                        msg = await self.cal_msg(c)
                        if self.sessions.get(s.id) is s:
                            s.send(msg)
                    asyncio.ensure_future(send())

    # ------------------------------------------------------------ to-do lists

    def _todo_entities(self, c: dict) -> list[str]:
        return [c["entity"]] + [x for x in c.get("also", []) if x != c["entity"]]

    async def todo_msg(self, c: dict, limit: int = TODO_TO_DISPLAY, max_bytes: int = TODO_MSG_BYTES) -> dict:
        """A to-do tile's items: open ones by due date, then done ones (unless
        the tile leaves them off), at most limit, and fewer if the message
        would not fit in max_bytes. c in each item is the tile index of its
        list (its colour on the display). Done items older than two days are
        left out. "o" is how many items are open in all, and "m" how many
        open ones were left out, so a tile can count them and say "+ N more"."""
        now = time.time()
        items = []
        for i, eid in enumerate(self._todo_entities(c)):
            for it in await self.todos.items(self.backend, eid):
                if it["st"] == "done" and (c.get("done") is False or now - (it.get("done_at") or now) > 2 * 86400):
                    continue
                items.append({**it, "ci": i})
        items = T.order(items)
        all_open = [x for x in items if x["st"] != "done"]
        opened = all_open[:limit]
        items = opened + [x for x in items if x["st"] == "done"][: max(0, min(8, limit - len(opened)))]
        names = []
        for eid in self._todo_entities(c):
            e = self.backend.get(eid)
            names.append(E.clip(e.name if e else eid.split(".", 1)[1], 23))
        st = {"open": 0, "done": 1, "checking": 2}
        out = []
        for x in items:
            o = {"i": T.short_id(x["id"]), "t": x["t"], "s": st[x["st"]], "c": x["ci"]}
            if x["due"] is not None:
                o["d"] = int(x["due"])
                if x["allday"]:
                    o["a"] = 1
            if x["p"]:
                o["p"] = 1
            out.append(o)
        msg = {"t": "todo", "e": E.todo_key(c), "cn": names, "ce": self._todo_entities(c), "l": out,
               "o": len(all_open)}
        # Too big for the display: leave out done items first, then the last open ones.
        budget = max_bytes - 64
        size = len(json.dumps(msg, separators=(",", ":"), ensure_ascii=False).encode())
        while out and size > budget:
            k = max((j for j, o in enumerate(out) if o["s"] != 0), default=len(out) - 1)
            gone = out.pop(k)
            size -= len(json.dumps(gone, separators=(",", ":"), ensure_ascii=False).encode()) + 1
        sent_open = sum(1 for o in out if o["s"] == 0)
        if len(all_open) > sent_open:
            msg["m"] = len(all_open) - sent_open
        return msg

    def refresh_todo(self, entity_id: str) -> None:
        """A list changed: send it again to the displays showing it."""
        self.todos.invalidate(entity_id)
        for s in list(self.sessions.values()):
            if s.proto < 8:
                continue
            for c in self.registry.tiles(s.id):
                if E.drawn_kind(c["entity"], c) == "todo" and entity_id in self._todo_entities(c):
                    s.due[("todo", E.todo_key(c))] = time.time() + TODO_EVERY
                    async def send(s=s, c=c):
                        msg = await self.todo_msg(c, s.todo_items, s.max_msg)
                        if self.sessions.get(s.id) is s:
                            s.send(msg)
                    try:
                        asyncio.get_running_loop().create_task(send())
                    except RuntimeError:    # no event loop (a test calling this directly)
                        pass

    def pushed_todo(self, name: str, data) -> str:
        entity_id = self.todos.push(name, data)
        self.backend.feeds.put_state(self.todos.pushed_state(entity_id))
        self.refresh_todo(entity_id)
        return entity_id

    async def tick_todo(self, entity_id: str, sid: str, action: str, display: str = "", display_name: str = "") -> None:
        """An item ticked (action "done") or unticked ("open") on a display."""
        it = self.todos.find(entity_id, sid)
        if not it:
            raise E.ActionError("that item has gone")
        status = "done" if action == "done" else "open"
        rev = self.todos.tick(entity_id, it["id"], status)
        log.info("to-do %s: %r %s on %s", entity_id, it["t"], status, display or "?")
        if entity_id in self.todos.pushed:
            self.backend.feeds.put_state(self.todos.pushed_state(entity_id))
            ev = {"item": it["id"], "action": status, "rev": rev, "display": display,
                  "display_name": display_name,
                  "at": dt.datetime.now(self.todos.tz).isoformat(timespec="seconds")}
            if self.mqtt:
                self.mqtt.publish(f"{self.mqtt.prefix}/todo/{entity_id[len(T.PUSHED):]}/event", json.dumps(ev))
            try:
                await self.backend.fire_event("had_todo", {**ev, "list": entity_id})
            except Exception as err:
                log.warning("had_todo event: %s", err)
        else:
            await self.backend.call_service("todo", "update_item", {
                "entity_id": entity_id, "item": it["id"],
                "status": "completed" if status == "done" else "needs_action"})
        self.refresh_todo(entity_id)

    async def _todo_from_display(self, s: DisplaySession, m: dict) -> None:
        entity_id = m.get("e")
        on = {x for c in self.registry.tiles(s.id) if E.drawn_kind(c["entity"], c) == "todo"
              for x in self._todo_entities(c)}
        if entity_id not in on:
            s.send({"t": "error", "msg": f"{entity_id} is not on this display"})
            return
        name = self.display_names().get(s.id) or s.hello.get("name", "")
        try:
            await self.tick_todo(entity_id, str(m.get("i") or ""), m.get("a"), s.id, name)
        except Exception as err:
            log.warning("%s: to-do %s failed: %s", s.id, entity_id, err)
            s.send({"t": "error", "msg": E.clip(str(err), 80)})
            self.refresh_todo(entity_id)            # undo the display's guess

    async def api_todos(self, request: web.Request) -> web.Response:
        out = []
        for eid, e in self.backend.states().items():
            if eid.startswith("todo."):
                out.append({"entity": eid, "name": e.name, "pushed": eid in self.todos.pushed, "open": e.state})
        return web.json_response({"lists": sorted(out, key=lambda x: x["name"].lower())})

    async def api_todo_items(self, request: web.Request) -> web.Response:
        eid = request.match_info["entity_id"]
        return web.json_response({"entity": eid, "items": await self.todos.items(self.backend, eid)})

    async def api_todo_push(self, request: web.Request) -> web.Response:
        try:
            eid = self.pushed_todo(request.match_info["name"], await self._json(request))
        except ConfigError as err:
            return web.json_response({"error": str(err)}, status=400)
        return web.json_response({"entity": eid, "items": len(self.todos.pushed[eid]["items"])})

    async def api_todo_push_delete(self, request: web.Request) -> web.Response:
        eid = T.PUSHED + T.list_key(request.match_info["name"])
        if not self.todos.remove_pushed(eid):
            return web.json_response({"error": "no such pushed list"}, status=404)
        self.backend.feeds.drop_state(eid)
        return web.json_response({"ok": True})

    def signs_msg(self, display_id: str, now: float | None = None) -> dict:
        """The signs on now for this display, oldest first (it shows the last)."""
        now = now or time.time()
        out = []
        for m in reversed(self.messages.all()):
            if M.active_sign(m, now) and self._is_for(display_id, m["displays"]):
                out.append({"id": m["id"], "lay": 1 if m["layout"] == "banner" else 0,
                            "bg": int(m["bg"][1:], 16), "fg": int(m["fg"][1:], 16), "ac": int(m["accent"][1:], 16),
                            "pl": int(m["pulse"]), "ttl": m["sign_title"], "end": int(m["ends"] or 0),
                            "snd": "" if m["sound"] == "none" else m["sound"], "vol": m["volume"],
                            "ln": [{"t": ln["text"], "z": ln["size"], "a": "lcr".index(ln["align"][0]),
                                    **({"c": int(ln["colour"][1:], 16)} if ln["colour"] else {})}
                                   for ln in m["lines"]]})
        return {"t": "signs", "l": out[-MAX_SIGNS:]}

    def push_signs(self, force: bool = False) -> None:
        """Send each display its signs when the set on now has changed."""
        now = time.time()
        for s in list(self.sessions.values()):
            if s.proto < 5:
                continue
            msg = self.signs_msg(s.id, now)
            key = json.dumps(msg, sort_keys=True)
            if force or self._signs_sent.get(s.id) != key:
                self._signs_sent[s.id] = key
                s.send(msg)

    async def apply_rules(self) -> None:
        """Calendar rules: a sign while a matching event is on."""
        now = time.time()
        tz = self._tz()
        changed = False
        for i, r in enumerate(self.calendars.rules):
            sid = f"cal-rule-{i}"
            evs = await self.calendars.events(self.backend, r["calendar"], now - 1, now + 1)
            hit = next((e for e in evs if e["s"] <= now < e["e"] and not e["allday"]
                        and r["match"].casefold() in e["t"].casefold()), None)
            old = self.messages.get(sid)
            if not hit:
                if old:
                    self.messages.remove(sid)
                    changed = True
                continue
            text = (r["text"].replace("{title}", hit["t"]).replace("{location}", hit["loc"])
                    .replace("{end}", "{until}"))
            want = {"type": "sign", "id": sid, "style": r["style"], "layout": r["layout"],
                    "text": text, "until": hit["e"], "displays": r["displays"], "source": "calendar"}
            if r["title"]:
                want["title"] = r["title"].replace("{title}", hit["t"])
            sig = json.dumps([want, int(hit["s"])], sort_keys=True)
            if old and old.get("rule_sig") == sig:
                continue
            try:
                m = self.messages.add(want, source="calendar", tz=tz)
                m["rule_sig"] = sig
                changed = True
                log.info("calendar rule %d: sign for %r until %s", i + 1, hit["t"], M.clock_text(hit["e"], tz))
            except ConfigError as err:
                log.warning("calendar rule %d: %s", i + 1, err)
        # Rules removed or renumbered: their signs go too.
        for m in list(self.messages.items.values()):
            if m["id"].startswith("cal-rule-") and int(m["id"].rsplit("-", 1)[1]) >= len(self.calendars.rules):
                self.messages.remove(m["id"])
                changed = True
        if changed:
            self.push_signs()
            self._messages_changed()

    def pushed_calendar(self, name: str, data) -> str:
        entity_id = self.calendars.push(name, data)
        self.backend.feeds.put_state(self.calendars.pushed_state(entity_id))
        self.refresh_calendar(entity_id)
        return entity_id

    async def api_calendars(self, request: web.Request) -> web.Response:
        cals = []
        for eid, e in sorted(self.backend.states().items()):
            if eid.startswith("calendar."):
                cals.append({"entity": eid, "name": e.name, "pushed": eid in self.calendars.pushed,
                             "state": e.state, "now": e.attributes.get("message")})
        return web.json_response({"calendars": cals, "rules": self.calendars.rules, "styles": M.STYLES,
                                  "colours": M.COLOURS})

    async def api_calendar_events(self, request: web.Request) -> web.Response:
        eid = request.match_info["entity_id"]
        days = max(1, min(14, int(request.query.get("days", 3))))
        tz = self._tz()
        start = C.midnight(time.time(), tz)
        evs = await self.calendars.events(self.backend, eid, start, start + days * 86400)
        return web.json_response({"events": evs})

    async def api_calendar_rules(self, request: web.Request) -> web.Response:
        try:
            rules = self.calendars.set_rules(await self._json(request))
        except ConfigError as err:
            return web.json_response({"error": str(err)}, status=400)
        await self.apply_rules()
        return web.json_response({"rules": rules})

    async def api_calendar_push(self, request: web.Request) -> web.Response:
        try:
            eid = self.pushed_calendar(request.match_info["name"], await self._json(request))
        except ConfigError as err:
            return web.json_response({"error": str(err)}, status=400)
        return web.json_response({"entity": eid, "events": len(self.calendars.pushed[eid]["events"])})

    async def api_calendar_push_delete(self, request: web.Request) -> web.Response:
        eid = C.PUSHED + request.match_info["name"]
        if not self.calendars.remove_pushed(eid):
            return web.json_response({"error": "no such pushed calendar"}, status=404)
        self.backend.feeds.drop_state(eid)
        return web.json_response({"removed": eid})

    async def api_signs(self, request: web.Request) -> web.Response:
        now = time.time()
        return web.json_response({"signs": [m for m in self.messages.all() if m.get("type") == "sign"],
                                  "active": [m["id"] for m in self.messages.all() if M.active_sign(m, now)],
                                  "styles": M.STYLES, "colours": M.COLOURS, "presets": self.messages.presets})

    async def api_sign_presets(self, request: web.Request) -> web.Response:
        try:
            body = await self._json(request)
            presets = self.messages.set_presets(M.PRESETS if body == "defaults" else body)
        except ConfigError as err:
            return web.json_response({"error": str(err)}, status=400)
        for display_id in list(self.sessions):         # the Signs tiles' panels
            self.push_layout(display_id)
        self._messages_changed()
        return web.json_response({"presets": presets})

    # ------------------------------------------------------------ messages

    def _msg_sessions(self, m: dict) -> list[DisplaySession]:
        return [s for i, s in self.sessions.items() if self._is_for(i, m["displays"])]

    def msgs_msg(self, display_id: str) -> dict:
        """The display's message list, newest first."""
        out, size = [], 0
        for m in self.messages.all():
            if m["list"] and self._is_for(display_id, m["displays"]):
                item = {"id": m["id"], "sv": M.SEVERITIES.index(m["severity"]), "ttl": m["title"],
                        "msg": m["text"], "ts": int(m["ts"]), "ack": int(m["ack"]), "ad": int(bool(m["acked"]))}
                size += len(json.dumps(item))
                if len(out) >= MSGS_TO_DISPLAY or size > MSGS_MAX_BYTES:
                    break
                out.append(item)
        return {"t": "msgs", "l": out}

    def pop_msg(self, m: dict, s: DisplaySession, path: str | None = None) -> dict:
        p = {"t": "pop", "id": m["id"], "sv": M.SEVERITIES.index(m["severity"]), "ttl": m["title"],
             "msg": m["text"], "ts": int(m["ts"]), "s": m["seconds"], "ack": int(m["ack"]),
             "snd": "" if m["sound"] == "none" else m["sound"], "vol": m["volume"]}
        quiet = self.quiet_volume(s.id)
        if quiet is not None:
            p["vol"] = min(p["vol"], quiet)
        if path and s.hello.get("aud"):
            p["path"] = path
        return p

    def _old_alert(self, m: dict, s: DisplaySession) -> dict:
        """A popup for firmware before messages (0.8): its alert banner."""
        a = {"t": "alert", "snd": "" if m["sound"] == "none" else m["sound"], "vol": m["volume"],
             "ttl": E.clip(m["title"] or m["severity"].capitalize(), MAX_ALERT_TITLE),
             "msg": E.clip(m["text"], MAX_ALERT_TEXT), "s": m["seconds"] or 600}
        quiet = self.quiet_volume(s.id)
        if quiet is not None:
            a["vol"] = min(a["vol"], quiet)
        return a

    def send_messages(self, s: DisplaySession, popups: bool = False) -> None:
        """The list; with popups, the newest unacknowledged ones again (a
        display that was off, or restarted, still sees them)."""
        if s.proto < 4:
            return
        s.send(self.msgs_msg(s.id))
        if popups:
            waiting = [m for m in self.messages.unacked()
                       if m["popup"] and self._is_for(s.id, m["displays"])][-REPOP:]
            for m in waiting:
                s.send(self.pop_msg(m, s))

    def _messages_changed(self) -> None:
        self._admin_broadcast({"t": "messages"})
        if self.mqtt:
            self.mqtt.publish_state()

    async def post_message(self, data: dict, source: str = "api") -> dict:
        """Store a message and send it to its displays. Raises ConfigError."""
        if data.get("clear") and data.get("id"):
            gone = self.clear_messages(str(data["id"]))
            self.push_signs()
            return {"id": data["id"], "displays": [], "cleared": len(gone)}
        m = self.messages.add(data, source, tz=self._tz())
        targets = self._msg_sessions(m)
        if m.get("type") == "sign":
            self.push_signs()
            log.info("sign %s (%s, %s) %r to %s", m["id"], m["style"], source, m["sign_title"] or m["text"],
                     ", ".join(s.id for s in targets) or "no display online")
            self._messages_changed()
            return {"id": m["id"], "displays": [s.id for s in targets], "message": m}
        path = None
        if m["popup"] and m["speak"] and any(s.hello.get("aud") for s in targets):
            path = await self._speech(" ".join(x for x in (m["title"], m["text"]) if x), None)
        for s in targets:
            if s.proto >= 4:
                s.send(self.msgs_msg(s.id))
                if m["popup"]:
                    s.send(self.pop_msg(m, s, path))
            elif m["popup"]:
                s.send(self._old_alert(m, s))
        log.info("message %s (%s, %s) %r to %s", m["id"], m["severity"], source, m["title"] or m["text"],
                 ", ".join(s.id for s in targets) or "no display online")
        self._messages_changed()
        return {"id": m["id"], "displays": [s.id for s in targets], "message": m}

    def _withdrawn(self, gone: list[dict]) -> None:
        """Take messages off displays: close their popups, redraw lists."""
        if not gone:
            return
        touched = set()
        for m in gone:
            for s in self._msg_sessions(m):
                if s.proto >= 4:
                    s.send({"t": "unpop", "id": m["id"]})
                    touched.add(s.id)
        for display_id in touched:
            s = self.sessions.get(display_id)
            if s:
                s.send(self.msgs_msg(display_id))

    def ack_message(self, mid: str, by: str) -> list[dict]:
        """Acknowledge one message, or "all": everywhere at once. Returns the
        messages acknowledged now. Raises ConfigError for an unknown id."""
        if mid == "all":
            todo = self.messages.unacked()
        else:
            m = self.messages.get(mid)
            if not m:
                raise ConfigError(f"no message {mid!r}")
            todo = [] if m["acked"] else [m]
        done = [self.messages.ack(m["id"], by) for m in todo]
        if not done:
            return []
        self._withdrawn(done)
        for m in done:
            log.info("message %s acknowledged by %s", m["id"], by)
            if self.mqtt:
                self.mqtt.publish_ack(m)
            asyncio.ensure_future(self._fire("had_message_ack", {
                "id": m["id"], "title": m["title"], "text": m["text"], "severity": m["severity"], "by": by}))
        self._messages_changed()
        return done

    def clear_messages(self, which: str = "acked") -> list[dict]:
        """Remove a message by id, or "acked", or "all"."""
        if which in ("all", "acked"):
            gone = self.messages.clear(acked_only=which == "acked")
        else:
            m = self.messages.remove(which)
            if not m:
                raise ConfigError(f"no message {which!r}")
            gone = [m]
        self._withdrawn(gone)
        if gone:
            self.push_signs()
            self._messages_changed()
        return gone

    async def _fire(self, event: str, data: dict) -> None:
        try:
            await self.backend.fire_event(event, data)
        except Exception as err:
            log.warning("could not fire %s: %s", event, err)

    async def expire_forever(self) -> None:
        """Messages that expire, signs that start or end, and calendar rules."""
        last_rules = 0.0
        while True:
            try:
                if time.time() - last_rules >= RULES_EVERY:
                    last_rules = time.time()
                    await self.apply_rules()
                gone = self.messages.expire()
                if gone:
                    self._withdrawn(gone)
                    self._messages_changed()
                self.push_signs()
            except Exception:
                log.exception("message upkeep failed")
            await asyncio.sleep(EXPIRE_TICK)

    async def api_messages(self, request: web.Request) -> web.Response:
        return web.json_response({"messages": self.messages.all(), "defaults": self.messages.defaults,
                                  "severities": list(M.SEVERITIES), "sounds": list(M.SOUNDS),
                                  "mqtt": self.mqtt.status if self.mqtt else "off"})

    async def _json(self, request: web.Request):
        try:
            return await request.json()
        except ValueError:
            raise ConfigError("send JSON") from None

    async def api_message_post(self, request: web.Request) -> web.Response:
        try:
            data = await self._json(request)
            r = await self.post_message(data if isinstance(data, dict) else {}, source="admin page")
        except ConfigError as err:
            return web.json_response({"error": str(err)}, status=400)
        return web.json_response({"id": r["id"], "displays": r["displays"]})

    async def api_message_ack(self, request: web.Request) -> web.Response:
        try:
            done = self.ack_message(request.match_info["mid"], by="admin page")
        except ConfigError as err:
            return web.json_response({"error": str(err)}, status=404)
        return web.json_response({"acked": [m["id"] for m in done]})

    async def api_message_delete(self, request: web.Request) -> web.Response:
        try:
            gone = self.clear_messages(request.match_info.get("mid") or request.query.get("which", "all"))
        except ConfigError as err:
            return web.json_response({"error": str(err)}, status=404)
        return web.json_response({"removed": [m["id"] for m in gone]})

    async def api_message_defaults(self, request: web.Request) -> web.Response:
        try:
            d = self.messages.set_defaults(await self._json(request))
        except ConfigError as err:
            return web.json_response({"error": str(err)}, status=400)
        self._messages_changed()
        return web.json_response(d)

    # ------------------------------------------------------------ the radio

    def play(self, data: dict) -> list[str]:
        """Play a station (its name or number) or any audio URL on displays
        with a speaker. Raises ConfigError."""
        targets = [s for s in self.alert_targets(data.get("display", data.get("displays"))) if s.hello.get("aud")]
        station, url = data.get("station"), data.get("url")
        if url:
            if not str(url).startswith(("http://", "https://")):
                raise ConfigError("url must be http:// or https://")
            sid = "u" + hashlib.sha1(str(url).encode()).hexdigest()[:12]
            self._streams[sid] = str(url)
            name = str(data.get("name") or "Stream")
        else:
            i = None
            if isinstance(station, int) or (isinstance(station, str) and station.isdigit()):
                i = int(station) - 1 if int(station) >= 1 else int(station)
            else:
                names = [(r.get("name") or "").casefold() for r in self.radio]
                key = str(station or "").casefold()
                i = names.index(key) if key in names else (0 if not station and self.radio else None)
            if i is None or not 0 <= i < len(self.radio):
                raise ConfigError(f"no station {station!r}")
            sid, name = str(i), self.radio[i].get("name") or f"Station {i + 1}"
        msg = {"t": "play", "p": f"/stream/{sid}.wav", "n": E.clip(name, 31)}
        if data.get("volume") is not None:
            msg["vol"] = max(0, min(100, int(data["volume"])))
        for s in targets:
            s.send(msg)
        log.info("play %s on %s", name, ", ".join(s.id for s in targets) or "no display")
        return [s.id for s in targets]

    def timer(self, data: dict) -> list[str]:
        """Start a timer on displays: minutes and/or seconds, and a name."""
        try:
            secs = int(float(data.get("minutes") or 0) * 60 + float(data.get("seconds") or 0))
        except (TypeError, ValueError):
            raise ConfigError("minutes and seconds must be numbers") from None
        if not 0 < secs <= 24 * 3600:
            raise ConfigError("a timer runs from a second to 24 hours")
        targets = [s for s in self.alert_targets(data.get("display", data.get("displays"))) if s.proto >= 3]
        msg = {"t": "timer", "s": secs, "n": E.clip(str(data.get("name") or "Timer"), 23)}
        for s in targets:
            s.send(msg)
        log.info("timer %ss %r on %s", secs, msg["n"], ", ".join(s.id for s in targets) or "no display")
        return [s.id for s in targets]

    async def api_radio(self, request: web.Request) -> web.Response:
        return web.json_response({"stations": self.radio, "from_options": self.registry.radio() is None})

    async def api_radio_put(self, request: web.Request) -> web.Response:
        try:
            data = await request.json()
            stations = self.registry.set_radio((data or {}).get("stations") if isinstance(data, dict) else data)
        except ValueError:
            return web.json_response({"error": "send JSON"}, status=400)
        except ConfigError as err:
            return web.json_response({"error": str(err)}, status=400)
        for display_id, s in self.sessions.items():     # their station lists changed
            if s.hello.get("aud"):
                self.push_layout(display_id)
        return web.json_response({"stations": stations})

    async def api_display_settings(self, request: web.Request) -> web.Response:
        display_id = request.match_info["display_id"]
        before = self.registry.settings(display_id)["recent"]
        try:
            out = self.registry.set_settings(display_id, await request.json())
        except ValueError as err:
            return web.json_response({"error": str(err) if isinstance(err, ConfigError) else "send JSON"}, status=400)
        if out["recent"] != before:
            # Turned on, moved or resized: fill it now, and send the pages again.
            if out["recent"]["on"]:
                self.recent.update(display_id, self._recent_allowed(display_id), self._recent_size(display_id),
                                   force=True)
                self.recent.save()
            self.push_layout(display_id)
        s = self.sessions.get(display_id)
        if s and s.proto >= 3:
            s.send({"t": "scr", **self.screen_msg(display_id)})
        if s:
            self.send_glance(s)
        self._admin_displays()
        return web.json_response(out)

    async def api_recent_forget(self, request: web.Request) -> web.Response:
        """Start the display's Recent page over: forget what it learned."""
        display_id = request.match_info["display_id"]
        if not self.registry.get(display_id):
            return web.json_response({"error": "no such display"}, status=404)
        self.recent.forget(display_id)
        self.recent.save()
        self.push_layout(display_id)
        self._admin_displays()
        return web.json_response({"ok": True})

    async def api_timer(self, request: web.Request) -> web.Response:
        try:
            data = await request.json()
            return web.json_response({"displays": self.timer(data if isinstance(data, dict) else {})})
        except ValueError:
            return web.json_response({"error": "send JSON"}, status=400)
        except ConfigError as err:
            return web.json_response({"error": str(err)}, status=400)

    def stop(self, data: dict) -> list[str]:
        targets = [s for s in self.alert_targets(data.get("display", data.get("displays"))) if s.hello.get("aud")]
        for s in targets:
            s.send({"t": "stop"})
        return [s.id for s in targets]

    async def stream_get(self, request: web.Request) -> web.StreamResponse:
        """A station or URL as a WAV with no end, converted by ffmpeg as it
        plays, for as long as the display keeps reading."""
        name = request.match_info["name"]
        sid = name[:-4] if name.endswith(".wav") else ""
        url = self._streams.get(sid)
        if not url and sid.isdigit() and int(sid) < len(self.radio):
            url = self.radio[int(sid)]["url"]
        if not url:
            raise web.HTTPNotFound(text="no such stream")
        try:
            proc = await asyncio.create_subprocess_exec(
                "ffmpeg", "-nostdin", "-loglevel", "error", "-reconnect", "1", "-reconnect_streamed", "1",
                "-reconnect_delay_max", "5", "-i", url, "-vn", "-map_metadata", "-1", "-bitexact",
                "-f", "wav", "-acodec", "pcm_s16le", "-ar", str(STREAM_RATE), "-ac", "1", "-",
                stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE)
        except FileNotFoundError:
            raise web.HTTPServiceUnavailable(text="ffmpeg is not installed") from None
        resp = web.StreamResponse(headers={"Content-Type": "audio/wav", "Cache-Control": "no-cache"})
        await resp.prepare(request)
        log.info("streaming %s to %s", url, request.remote)
        try:
            while True:
                chunk = await proc.stdout.read(8192)
                if not chunk:
                    err = (await proc.stderr.read()).decode(errors="replace").strip()
                    if err:
                        log.warning("stream %s: %s", url, err[-200:])
                    break
                await resp.write(chunk)
        except (ConnectionError, asyncio.CancelledError):
            pass                        # the display stopped or changed station
        finally:
            if proc.returncode is None:
                proc.kill()
                await proc.wait()
        return resp

    async def api_play(self, request: web.Request) -> web.Response:
        try:
            data = await request.json()
            return web.json_response({"displays": self.play(data if isinstance(data, dict) else {})})
        except ValueError:
            return web.json_response({"error": "send JSON"}, status=400)
        except ConfigError as err:
            return web.json_response({"error": str(err)}, status=400)

    async def api_stop(self, request: web.Request) -> web.Response:
        try:
            data = await request.json()
        except ValueError:
            data = {}
        return web.json_response({"displays": self.stop(data if isinstance(data, dict) else {})})

    # ------------------------------------------------------------ video

    @property
    def videos(self) -> list[dict]:
        """The hub's own library, then the vault's ready videos."""
        own = self.registry.videos()
        ids = {v["id"] for v in own}
        return own + [v for v in self._vault_videos if v["id"] not in ids]

    async def vault_forever(self) -> None:
        """Keep the vault's list of ready videos, every minute."""
        while True:
            try:
                got = await self.vault.ready()
                if self._vault_error:
                    log.info("video vault %s: back", self.vault.url)
                self._vault_error = ""
                if got != self._vault_videos:
                    self._vault_videos = got
                    self._sync_video_entities()
                    self._push_video_layouts()
                    log.info("video vault %s: %d videos", self.vault.url, len(got))
            except VT.VaultError as err:
                if str(err) != self._vault_error:
                    log.warning("video vault %s: %s", self.vault.url, err)
                self._vault_error = str(err)
            except Exception:           # never let the loop die
                log.exception("video vault")
            await asyncio.sleep(60)

    def _push_video_layouts(self) -> None:
        """Tiles show the videos' names: send layouts that have any again."""
        for display_id in list(self.sessions):
            if any(c["entity"].startswith(V.DOMAIN + ".") for c in self.registry.tiles(display_id)):
                self.push_layout(display_id)

    def _sync_video_entities(self, notify: bool = True) -> None:
        """The library as entities of the hub's own (video.<id>), so the admin
        page lists them and tiles can show them."""
        feeds = getattr(self.backend, "feeds", None)
        if feeds is None:
            return
        now = {V.entity_id(v): v for v in self.videos}
        for eid in self._video_entities - set(now):
            feeds.drop_state(eid)
        for v in now.values():
            feeds.put_state(V.entity_state(v), notify=notify)
        self._video_entities = set(now)

    def video_targets(self, which) -> list[DisplaySession]:
        return [s for s in self.alert_targets(which) if s.hello.get("vid")]

    def video(self, data: dict) -> list[str]:
        """Play a video on displays that play video: one from the library
        (`video`: its id, name or number) or any `url` ffmpeg reads. Options:
        `name`, `volume` (0-100, sets the display's volume), `start`
        (seconds in), `loop`, `quality` (2 best .. 31 smallest) and `fps`.
        Raises ConfigError."""
        key, url = data.get("video"), data.get("url")
        vault_id = None
        if url:
            try:
                url = V.check_url(url)
            except V.VideoError as err:
                raise ConfigError(str(err)) from None
            name = str(data.get("name") or url.rstrip("/").rsplit("/", 1)[-1] or "Video")
        else:
            item = V.find(self.videos, key)
            if not item:
                raise ConfigError(f"no video {key!r} in the library" if key else "say which video or url")
            url, name = item["url"], str(data.get("name") or item["name"])
            vault_id = item.get("vault")
        try:
            start = max(0.0, float(data.get("start") or 0))
            quality = int(data["quality"]) if data.get("quality") not in (None, "") else None
            fps = int(data["fps"]) if data.get("fps") not in (None, "") else None
            vol = None if data.get("volume") in (None, "") else max(0, min(100, int(data["volume"])))
        except (TypeError, ValueError):
            raise ConfigError("start, quality, fps and volume must be numbers") from None
        loop = data.get("loop") in (True, "true", "yes", 1, "1")
        sid = "v" + hashlib.sha1(f"{url}|{start:g}|{loop}".encode()).hexdigest()[:12]
        self._live_videos.pop(sid, None)
        self._live_videos[sid] = {"url": url, "start": start, "loop": loop, "name": name, "vault": vault_id}
        while len(self._live_videos) > MAX_LIVE_VIDEOS:
            del self._live_videos[next(iter(self._live_videos))]
        targets = self.video_targets(data.get("display", data.get("displays")))
        for s in targets:
            p = V.params_for(s.hello, quality, fps)
            msg = {"t": "video", "p": f"/video/{sid}.avi?{V.query(p)}", "n": E.clip(name, 47),
                   "w": p["w"], "h": p["h"]}
            if s.hello.get("fw") == "virtual":
                # the browser plays the original itself (a vault video: its preview)
                msg["src"] = f"/video/{sid}.mp4" if vault_id else url
            if vol is not None:
                quiet = self.quiet_volume(s.id)
                msg["vol"] = vol if quiet is None else min(vol, quiet)
            s.send(msg)
        log.info("video %s on %s", name, ", ".join(s.id for s in targets) or "no display")
        return [s.id for s in targets]

    def video_stop(self, data: dict) -> list[str]:
        targets = self.video_targets(data.get("display", data.get("displays")))
        for s in targets:
            s.send({"t": "vstop"})
        return [s.id for s in targets]

    async def _video_report(self, s: DisplaySession, m: dict) -> None:
        """A display says how a video went: playing, end, stop (someone
        stopped it) or fail (with msg). The house hears of the last three."""
        st = str(m.get("st") or "")
        name = E.clip(str(m.get("n") or ""), 47)
        if st == "fail":
            log.warning("display %s: video %s failed: %s", s.id, name, m.get("msg"))
        else:
            log.info("display %s: video %s: %s", s.id, name, st)
        if st in ("end", "stop", "fail"):
            await self._fire("had_video_done", {"display": s.id, "name": name, "state": st,
                                                "message": str(m.get("msg") or "")})

    async def video_get(self, request: web.Request) -> web.StreamResponse:
        """A video converted by ffmpeg as it plays (videos.py), for as long as
        the display keeps reading."""
        name = request.match_info["name"]
        v = self._live_videos.get(name[:-4]) if name.endswith((".avi", ".mp4")) else None
        if not v:
            raise web.HTTPNotFound(text="no such video")
        if v.get("vault") and not self.vault:
            raise web.HTTPBadGateway(text="the video vault isn't set up on this hub")
        if name.endswith(".mp4"):
            if not v.get("vault"):
                raise web.HTTPNotFound(text="no such video")
            return await self._from_vault(request, self.vault.video_url(v["vault"], "/preview.mp4"), {}, "video/mp4")
        p = V.parse_query(request.query)
        url, headers = v["url"], ""
        if v.get("vault"):
            # The vault's copy for this display, when one fits and it plays
            # from the start; else convert its original live.
            if not v["start"] and not v["loop"]:
                resp = await self._from_vault(request, self.vault.video_url(v["vault"], "/fit"),
                                              self.vault.fit_params(p, p.get("kb", 0)), "video/x-msvideo")
                if resp is not None:
                    return resp
            url, headers = self.vault.source_url(v["vault"]), self.vault.ffmpeg_headers()
        try:
            proc = await asyncio.create_subprocess_exec(
                *V.ffmpeg_args(url, p, v["start"], v["loop"], headers),
                stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE)
        except FileNotFoundError:
            raise web.HTTPServiceUnavailable(text="ffmpeg is not installed") from None
        log.info("video %s to %s as %dx%d %d fps%s", v["url"], request.remote, p["w"], p["h"], p["fps"],
                 " with sound" if p["a"] else "")
        # Answer once ffmpeg has written something, so a source it can't
        # open (403, a dead host, not a video) gets an error with the reason
        # instead of an empty video. The display waits up to 15 s for this.
        try:
            chunk = await proc.stdout.read(32768)
        except asyncio.CancelledError:
            proc.kill()
            await proc.wait()
            raise
        if not chunk:
            err = (await proc.stderr.read()).decode(errors="replace").strip()
            await proc.wait()
            log.warning("video %s: %s", v["url"], err[-300:] or "ffmpeg wrote nothing")
            raise web.HTTPBadGateway(text=V.ffmpeg_reason(err))
        resp = web.StreamResponse(headers={"Content-Type": "video/x-msvideo", "Cache-Control": "no-cache"})
        try:
            await resp.prepare(request)
            while True:
                await resp.write(chunk)
                chunk = await proc.stdout.read(32768)
                if not chunk:
                    err = (await proc.stderr.read()).decode(errors="replace").strip()
                    if err:
                        log.warning("video %s: %s", v["url"], err[-300:])
                    break
        except (ConnectionError, asyncio.CancelledError):
            pass                        # the display stopped it, or moved on
        finally:
            if proc.returncode is None:
                proc.kill()
                await proc.wait()
        return resp

    async def _from_vault(self, request: web.Request, url: str, params: dict, ctype: str):
        """Pass a file from the vault on, ranges and all. None when the vault
        has no copy that fits (404), so the caller converts live instead."""
        fwd = {k: request.headers[k] for k in ("Range", "If-Range") if k in request.headers}
        try:
            r = await self.vault.session().get(url, params=params, headers=fwd)
        except (aiohttp.ClientError, TimeoutError) as err:
            log.warning("video vault %s: %s", self.vault.url, err)
            raise web.HTTPBadGateway(text="the video vault can't be reached") from None
        try:
            if r.status == 404 and params:
                return None
            if r.status not in (200, 206):
                raise web.HTTPBadGateway(text=f"the video vault said {r.status} {r.reason}")
            hdrs = {"Content-Type": ctype, "Cache-Control": "no-cache"}
            for k in ("Content-Length", "Content-Range", "Accept-Ranges"):
                if k in r.headers:
                    hdrs[k] = r.headers[k]
            resp = web.StreamResponse(status=r.status, headers=hdrs)
            await resp.prepare(request)
            log.info("video from the vault to %s: %s%s", request.remote, url.rsplit("/", 2)[-2],
                     f" (copy {r.headers['X-Vault-Copy']})" if "X-Vault-Copy" in r.headers else "")
            try:
                async for chunk in r.content.iter_chunked(65536):
                    await resp.write(chunk)
            except (ConnectionError, asyncio.CancelledError, aiohttp.ClientError):
                pass                    # the display stopped it, or moved on
            return resp
        finally:
            r.release()

    async def api_video(self, request: web.Request) -> web.Response:
        try:
            data = await request.json()
            return web.json_response({"displays": self.video(data if isinstance(data, dict) else {})})
        except ValueError as err:
            msg = str(err) if isinstance(err, ConfigError) else "send JSON"
            return web.json_response({"error": msg}, status=400)

    async def api_video_stop(self, request: web.Request) -> web.Response:
        try:
            data = await request.json()
        except ValueError:
            data = {}
        return web.json_response({"displays": self.video_stop(data if isinstance(data, dict) else {})})

    async def api_videos(self, request: web.Request) -> web.Response:
        out = {"videos": self.registry.videos()}
        if self.vault:
            out["vault"] = {"url": self.vault.url, "videos": self._vault_videos, "error": self._vault_error}
        return web.json_response(out)

    async def api_videos_put(self, request: web.Request) -> web.Response:
        try:
            data = await request.json()
            videos = self.registry.set_videos((data or {}).get("videos") if isinstance(data, dict) else data)
        except ValueError as err:
            msg = str(err) if isinstance(err, ConfigError) else "send JSON"
            return web.json_response({"error": msg}, status=400)
        self._sync_video_entities()
        self._push_video_layouts()
        return web.json_response({"videos": videos})

    async def _speech(self, text: str, engine: str | None) -> str | None:
        key = hashlib.sha1(f"{engine}|{text}".encode()).hexdigest()[:16]
        now = time.time()
        for k, (made, _) in list(self._audio.items()):
            if now - made > AUDIO_KEEP_S:
                del self._audio[k]
        if key not in self._audio:
            wav = await self.backend.tts_wav(text, engine)
            if not wav:
                return None
            while len(self._audio) >= AUDIO_KEEP_N:
                del self._audio[min(self._audio, key=lambda k: self._audio[k][0])]
            self._audio[key] = (now, wav)
        return f"/audio/{key}.wav"

    async def audio_get(self, request: web.Request) -> web.Response:
        name = request.match_info["name"]
        item = self._audio.get(name[:-4]) if name.endswith(".wav") else None
        if not item:
            raise web.HTTPNotFound(text="no such sound")
        return web.Response(body=item[1], content_type="audio/wav")

    async def api_alert(self, request: web.Request) -> web.Response:
        try:
            data = await request.json()
        except ValueError:
            return web.json_response({"error": "send JSON"}, status=400)
        try:
            return web.json_response(await self.alert(data if isinstance(data, dict) else {}))
        except ConfigError as err:
            return web.json_response({"error": str(err)}, status=400)

    # ------------------------------------------------------------ firmware updates

    def update_offer(self, display_id: str, force: bool = False) -> F.Image | None:
        info = self.registry.displays().get(display_id, {}).get("info", {})
        s = self.sessions.get(display_id)
        return self.firmware.offer(s.hello if s else info, force) if self.firmware else None

    def start_update(self, display_id: str, force: bool = False) -> F.Image | None:
        """Tell a connected display to install the image offered to it (with
        force, the hub's image for its board even if not newer)."""
        s = self.sessions.get(display_id)
        img = self.update_offer(display_id, force)
        if not s or not img:
            return None
        if s.ota and s.ota.get("st") == "dl" and time.time() - s.ota.get("at", 0) < 60:
            return img                          # already on its way
        log.info("display %s: updating firmware %s -> %s", display_id, s.hello.get("fw"), img.version)
        s.ota = {"st": "start", "pct": 0, "msg": None, "at": time.time()}
        s.send({"t": "ota", "path": f"/fw/{img.path.name}", "ver": img.version,
                "size": img.size, "sha": img.sha256})
        self._admin_displays()
        return img

    async def firmware_get(self, request: web.Request) -> web.StreamResponse:
        path = self.firmware.path(request.match_info["name"]) if self.firmware else None
        if not path:
            raise web.HTTPNotFound(text="no such firmware")
        return web.FileResponse(path, headers={"Content-Type": "application/octet-stream"})

    async def api_firmware(self, request: web.Request) -> web.Response:
        return web.json_response({"images": self.firmware.json() if self.firmware else [],
                                  "auto_update": self.auto_update})

    async def api_firmware_post(self, request: web.Request) -> web.Response:
        if not self.firmware:
            return web.json_response({"error": "firmware updates are off"}, status=409)
        if request.content_type.startswith("multipart/"):
            data = b""
            async for part in (await request.multipart()):
                if part.name == "file":
                    data = await part.read(decode=False)
        else:
            data = await request.read()
        try:
            img = self.firmware.add(data)
        except F.FirmwareError as err:
            return web.json_response({"error": str(err)}, status=400)
        self._admin_displays()
        return web.json_response(img.json())

    async def api_display_update(self, request: web.Request) -> web.Response:
        display_id = request.match_info["display_id"]
        if display_id not in self.sessions:
            return web.json_response({"error": "that display is not connected"}, status=409)
        force = request.query.get("force") in ("1", "true", "yes")
        img = self.start_update(display_id, force)
        if not img:
            return web.json_response({"error": "no firmware for that display" if force
                                      else "no newer firmware for that display"}, status=409)
        return web.json_response({"ok": True, "version": img.version})

    # ------------------------------------------------------------ admin

    def displays_json(self) -> list[dict]:
        out = []
        for display_id, d in sorted(self.registry.displays().items()):
            s = self.sessions.get(display_id)
            out.append({"id": display_id, "name": d.get("name", ""), "pages": d.get("pages", []),
                        "scenes": d.get("scenes", []),
                        "info": d.get("info", {}), "last_seen": d.get("last_seen"),
                        "online": bool(s), "since": s.since if s else None,
                        "update": (img.version if (img := self.update_offer(display_id)) else None),
                        **self.registry.settings(display_id),
                        "recent_shown": self.recent.shown(display_id),
                        "ota": s.ota if s else None})
        return out

    def _admin_broadcast(self, msg: dict) -> None:
        data = json.dumps(msg, ensure_ascii=False)
        for ws in list(self.admins):
            asyncio.ensure_future(self._admin_send(ws, data))

    async def _admin_send(self, ws: web.WebSocketResponse, data: str) -> None:
        try:
            await ws.send_str(data)
        except (ConnectionResetError, RuntimeError):
            self.admins.discard(ws)

    def scenes_json(self) -> list[dict]:
        states = self.backend.states()
        used: dict[str, list[str]] = {}
        for display_id, d in self.registry.displays().items():
            for sid in d.get("scenes", []):
                used.setdefault(sid, []).append(display_id)
        return sorted(({"id": sid, "name": sc["name"], "entities": sc.get("entities", {}),
                        "locked": bool(sc.get("locked")), "on": S.is_on(sc, states),
                        "displays": used.get(sid, [])}
                       for sid, sc in self.registry.scenes().items()), key=lambda x: x["name"].lower())

    def _admin_scenes(self, only_if_changed: bool = False) -> None:
        scenes = self.scenes_json()
        on = {x["id"] for x in scenes if x["on"]}
        if only_if_changed and on == self._scenes_on:
            return
        self._scenes_on = on
        self._admin_broadcast({"t": "scenes", "scenes": scenes})

    def _admin_displays(self) -> None:
        self._admin_broadcast({"t": "displays", "displays": self.displays_json()})

    async def admin_ws(self, request: web.Request) -> web.WebSocketResponse:
        ws = web.WebSocketResponse(heartbeat=30)
        await ws.prepare(request)
        self.admins.add(ws)
        await ws.send_json({"t": "displays", "displays": self.displays_json()})
        await ws.send_json({"t": "scenes", "scenes": self.scenes_json()})
        try:
            async for _ in ws:
                pass
        finally:
            self.admins.discard(ws)
        return ws

    async def api_info(self, request: web.Request) -> web.Response:
        return web.json_response({
            "backend": self.backend.name, "status": self.backend.status(),
            "version": __version__, "proto": PROTO,
            "limits": {"pages": E.MAX_PAGES, "tiles_per_page": E.MAX_TILES_PER_PAGE,
                       "tiles": E.MAX_TILES, "large_width": E.LARGE_WIDTH,
                       "tiles_per_page_large": E.MAX_TILES_PER_PAGE_LARGE, "tiles_large": E.MAX_TILES_LARGE, "rich_tiles": E.MAX_RICH_TILES, "name": E.MAX_NAME, "page_name": E.MAX_PAGE_NAME,
                       "scenes": S.MAX_SCENES, "display_scenes": S.MAX_DISPLAY_SCENES,
                       "scene_entities": S.MAX_SCENE_ENTITIES, "scene_name": S.MAX_SCENE_NAME},
            "scene_kinds": list(S.SCENE_KINDS),
            "kinds": E.KIND_BY_DOMAIN,
            "views": list(W.VIEWS), "view_domains": sorted(E.NUMERIC_DOMAINS),
            "hours": list(W.HOURS_CHOICES), "default_hours": W.DEFAULT_HOURS,
            "wide_by_default": sorted(E.WIDE_BY_DEFAULT),
        })

    async def api_entities(self, request: web.Request) -> web.Response:
        states = sorted(self.backend.states().values(), key=lambda e: e.entity_id)
        return web.json_response([e.as_dict() for e in states if E.tile_kind(e.entity_id)])

    async def api_entity_action(self, request: web.Request) -> web.Response:
        body = await request.json()
        try:
            await self.act(request.match_info["entity_id"], body.get("a"), body.get("v"))
        except (E.ActionError, ValueError) as err:
            return web.json_response({"ok": False, "err": str(err)}, status=400)
        return web.json_response({"ok": True})

    async def api_mock_state(self, request: web.Request) -> web.Response:
        """Mock backend only: set an entity's state directly, as if a sensor
        reported it or someone used a wall switch."""
        set_state = getattr(self.backend, "set_state", None)
        if not set_state:
            raise web.HTTPNotFound(text="only the mock backend can set states directly")
        body = await request.json()
        entity_id = request.match_info["entity_id"]
        if not self.backend.get(entity_id) or not isinstance(body.get("state"), str):
            return web.json_response({"ok": False, "err": "unknown entity or no state"}, status=400)
        set_state(entity_id, body["state"], **(body.get("attributes") or {}))
        return web.json_response({"ok": True})

    async def api_displays(self, request: web.Request) -> web.Response:
        return web.json_response(self.displays_json())

    async def api_display_put(self, request: web.Request) -> web.Response:
        display_id = request.match_info["display_id"]
        try:
            self.registry.set_layout(display_id, await request.json())
        except (ConfigError, ValueError) as err:
            return web.json_response({"ok": False, "err": str(err)}, status=400)
        self.push_layout(display_id)
        self._admin_displays()
        return web.json_response({"ok": True})

    async def api_display_delete(self, request: web.Request) -> web.Response:
        display_id = request.match_info["display_id"]
        if not self.registry.delete(display_id):
            raise web.HTTPNotFound()
        self.push_layout(display_id)          # an online display shows "not set up" again
        self._admin_displays()
        return web.json_response({"ok": True})

    # ------------------------------------------------------------ admin: scenes

    async def api_scenes(self, request: web.Request) -> web.Response:
        return web.json_response(self.scenes_json())

    async def api_scene_post(self, request: web.Request) -> web.Response:
        """A new scene: {name, entities, locked}, or {name, capture: [entity ids]}
        to take the entities' current state."""
        body = await request.json()
        capture = body.get("capture") if isinstance(body, dict) else None
        try:
            if capture is not None:
                if not isinstance(capture, list) or not all(isinstance(x, str) for x in capture):
                    raise ConfigError("capture must be a list of entity ids")
                values = {eid: v for eid in capture
                          if (v := S.capture(eid, self.backend.get(eid))) is not None}
                if not values:
                    raise ConfigError("none of those entities can be captured (unavailable, or not a light, switch or thermostat)")
                body = {**body, "entities": values}
            scene_id = self.registry.add_scene(body)
        except (ConfigError, ValueError) as err:
            return web.json_response({"ok": False, "err": str(err)}, status=400)
        self.scenes_changed()
        return web.json_response({"ok": True, "id": scene_id})

    async def api_scene_put(self, request: web.Request) -> web.Response:
        scene_id = request.match_info["scene_id"]
        try:
            self.registry.set_scene(scene_id, await request.json())
        except (ConfigError, ValueError) as err:
            return web.json_response({"ok": False, "err": str(err)}, status=400)
        self.scenes_changed()
        return web.json_response({"ok": True})

    async def api_scene_delete(self, request: web.Request) -> web.Response:
        scene_id = request.match_info["scene_id"]
        if not self.registry.scene(scene_id):
            raise web.HTTPNotFound()
        had = self.registry.delete_scene(scene_id)
        self.scenes_changed(had)
        return web.json_response({"ok": True})

    async def api_scene_apply(self, request: web.Request) -> web.Response:
        try:
            failed = await self.apply_scene(request.match_info["scene_id"])
        except S.SceneError as err:
            return web.json_response({"ok": False, "err": str(err)}, status=404)
        return web.json_response({"ok": not failed, "failed": failed,
                                  "err": "; ".join(failed) if failed else None})

    async def api_scene_capture(self, request: web.Request) -> web.Response:
        """Take the current state of the scene's entities, or of the
        entities listed in the body: {"entities": [ids]}."""
        body = await request.json() if request.can_read_body else {}
        ids = body.get("entities") if isinstance(body, dict) else None
        try:
            skipped = self.capture_scene(request.match_info["scene_id"], ids)
        except (S.SceneError, ConfigError, ValueError) as err:
            return web.json_response({"ok": False, "err": str(err)}, status=400)
        return web.json_response({"ok": True, "skipped": skipped})

    async def api_identify(self, request: web.Request) -> web.Response:
        ok = self.identify(request.match_info["display_id"])
        return web.json_response({"ok": ok, "err": None if ok else "that display is not connected"},
                                 status=200 if ok else 409)


def make_app(hub: Hub) -> web.Application:
    @web.middleware
    async def guard(request: web.Request, handler):
        if (hub.admin_allowed and request.path not in PUBLIC_PATHS
                and not request.path.startswith(PUBLIC_PREFIXES) and not hub.admin_allowed(request.remote)):
            raise web.HTTPForbidden(text="The hub's admin page is only open through Home Assistant "
                                         "(Settings > Add-ons > Display Hub > Open web UI).")
        return await handler(request)

    # Big enough for a firmware upload.
    app = web.Application(middlewares=[guard], client_max_size=F.MAX_IMAGE + 64 * 1024)

    def page(name):
        async def handler(request):
            return web.FileResponse(STATIC / name)
        return handler

    app.add_routes([
        web.get("/", page("index.html")),
        web.get("/virtual", page("virtual.html")),
        web.get("/ws", hub.display_ws),
        web.get("/api/live", hub.admin_ws),
        web.get("/api/info", hub.api_info),
        web.get("/api/entities", hub.api_entities),
        web.post("/api/entities/{entity_id}/action", hub.api_entity_action),
        web.post("/api/mock/{entity_id}", hub.api_mock_state),
        web.get("/api/displays", hub.api_displays),
        web.put("/api/displays/{display_id}", hub.api_display_put),
        web.delete("/api/displays/{display_id}", hub.api_display_delete),
        web.post("/api/displays/{display_id}/identify", hub.api_identify),
        web.post("/api/displays/{display_id}/update", hub.api_display_update),
        web.get("/api/firmware", hub.api_firmware),
        web.post("/api/firmware", hub.api_firmware_post),
        web.get("/fw/{name}", hub.firmware_get),
        web.post("/api/alert", hub.api_alert),
        web.get("/api/messages", hub.api_messages),
        web.get("/api/signs", hub.api_signs),
        web.put("/api/signs/presets", hub.api_sign_presets),
        web.get("/api/calendars", hub.api_calendars),
        web.put("/api/calendars/rules", hub.api_calendar_rules),
        web.get("/api/calendars/{entity_id}/events", hub.api_calendar_events),
        web.put("/api/calendars/push/{name}", hub.api_calendar_push),
        web.get("/api/todos", hub.api_todos),
        web.get("/api/todos/{entity_id}/items", hub.api_todo_items),
        web.put("/api/todos/push/{name}", hub.api_todo_push),
        web.delete("/api/todos/push/{name}", hub.api_todo_push_delete),
        web.delete("/api/calendars/push/{name}", hub.api_calendar_push_delete),
        web.post("/api/messages", hub.api_message_post),
        web.delete("/api/messages", hub.api_message_delete),
        web.put("/api/messages/defaults", hub.api_message_defaults),
        web.post("/api/messages/{mid}/ack", hub.api_message_ack),
        web.delete("/api/messages/{mid}", hub.api_message_delete),
        web.get("/audio/{name}", hub.audio_get),
        web.get("/stream/{name}", hub.stream_get),
        web.post("/api/play", hub.api_play),
        web.post("/api/stop", hub.api_stop),
        web.post("/api/timer", hub.api_timer),
        web.get("/video/{name}", hub.video_get),
        web.post("/api/video", hub.api_video),
        web.post("/api/video/stop", hub.api_video_stop),
        web.get("/api/videos", hub.api_videos),
        web.put("/api/videos", hub.api_videos_put),
        web.get("/api/radio", hub.api_radio),
        web.put("/api/radio", hub.api_radio_put),
        web.put("/api/displays/{display_id}/settings", hub.api_display_settings),
        web.post("/api/displays/{display_id}/recent/forget", hub.api_recent_forget),
        web.get("/api/scenes", hub.api_scenes),
        web.post("/api/scenes", hub.api_scene_post),
        web.put("/api/scenes/{scene_id}", hub.api_scene_put),
        web.delete("/api/scenes/{scene_id}", hub.api_scene_delete),
        web.post("/api/scenes/{scene_id}/apply", hub.api_scene_apply),
        web.post("/api/scenes/{scene_id}/capture", hub.api_scene_capture),
    ])
    app.router.add_static("/static/", STATIC)

    async def lifecycle(app):
        await hub.backend.start()
        refresher = asyncio.create_task(hub.refresh_forever())
        expirer = asyncio.create_task(hub.expire_forever())
        if hub.mqtt:
            hub.mqtt.start()
        if hub.firmware and hub.fetch_firmware:
            asyncio.create_task(fetch_release(hub))
        vaulter = asyncio.create_task(hub.vault_forever()) if hub.vault else None
        yield
        refresher.cancel()
        expirer.cancel()
        if vaulter:
            vaulter.cancel()
            await hub.vault.close()
        if hub.mqtt:
            await hub.mqtt.stop()
        await hub.backend.stop()
        for s in list(hub.sessions.values()):
            s.close()
            await s.ws.close()
        for ws in list(hub.admins):
            await ws.close()
    app.cleanup_ctx.append(lifecycle)
    return app


async def fetch_release(hub: Hub) -> None:
    """At start: the firmware released with this hub's version, from GitHub."""
    import aiohttp
    try:
        async with aiohttp.ClientSession(timeout=aiohttp.ClientTimeout(total=120)) as session:
            n = await hub.firmware.fetch_release(__version__, session)
    except Exception as err:            # never let this take the hub down
        log.warning("firmware download failed: %s", err)
        return
    if n:
        log.info("downloaded %d firmware image(s) for %s", n, __version__)
        hub._admin_displays()
        if hub.auto_update:
            for display_id in list(hub.sessions):
                hub.start_update(display_id)


# ---------------------------------------------------------------- mDNS

def lan_ip() -> str:
    """The address other machines on the LAN reach this one at."""
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        try:
            s.connect(("10.255.255.255", 1))      # no packet is sent
            return s.getsockname()[0]
        except OSError:
            return "127.0.0.1"


async def advertise(port: int, ip: str | None = None):
    """Announce the hub as _hadisplay._tcp so displays find it without being
    told an address. Returns something to pass to unadvertise(), or None if
    the zeroconf package is not installed."""
    try:
        from zeroconf import ServiceInfo
        from zeroconf.asyncio import AsyncZeroconf
    except ImportError:
        log.warning("zeroconf is not installed: displays will not find the hub by themselves")
        return None
    ip = ip or lan_ip()
    host = socket.gethostname().split(".")[0]
    info = ServiceInfo(
        "_hadisplay._tcp.local.", f"HA display hub on {host}._hadisplay._tcp.local.",
        addresses=[socket.inet_aton(ip)], port=port,
        properties={"path": "/ws", "proto": str(PROTO)}, server=f"{host}.local.")
    zc = AsyncZeroconf()
    await zc.async_register_service(info)
    log.info("advertising _hadisplay._tcp at %s:%d", ip, port)
    return zc, info


async def unadvertise(handle) -> None:
    if handle:
        zc, info = handle
        await zc.async_unregister_service(info)
        await zc.async_close()
