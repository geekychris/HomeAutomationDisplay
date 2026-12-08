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
import hashlib
import json
import logging
import socket
import time
from pathlib import Path
from typing import Callable

from aiohttp import WSMsgType, web

from . import __version__
from . import entities as E
from . import firmware as F
from . import scenes as S
from . import widgets as W
from .backends.base import Backend
from .registry import ConfigError, Registry

log = logging.getLogger(__name__)

PROTO = 3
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
PUBLIC_PREFIXES = ("/static/", "/fw/", "/audio/", "/stream/")
# The radio: streams converted for displays (ffmpeg), mono 32 kHz.
STREAM_RATE = 32000
MAX_RADIO = 8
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
        self.due: dict[tuple, float] = {}   # graph/forecast -> when to send it again
        self.ota: dict | None = None        # the last update progress it reported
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
                 fetch_firmware: bool = False, radio: list[dict] | None = None) -> None:
        self.backend = backend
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

    def layout_msg(self, display_id: str, proto: int = PROTO) -> dict:
        d = self.registry.get(display_id) or {}
        s = self.sessions.get(display_id)
        speaker = bool(s and s.hello.get("aud"))
        self._rev += 1
        pages = []
        for p in d.get("pages", []):
            # A speaker tile only where there is a speaker.
            tiles = [t for t in (E.tile_def(c["entity"], self.backend.get(c["entity"]), c, proto)
                                 for c in p["tiles"]) if t and (t["k"] != "speaker" or speaker)]
            pages.append({"n": E.clip(p["name"], E.MAX_PAGE_NAME), "tiles": tiles})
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
        s.due.clear()
        try:
            asyncio.get_running_loop().create_task(self.send_extras(s))
        except RuntimeError:            # no event loop (a test calling this directly)
            pass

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
            for s in list(self.sessions.values()):
                try:
                    await self.send_extras(s, only_due=True)
                except Exception:
                    log.exception("refreshing %s failed", s.id)

    def _on_state(self, e: E.EntityState) -> None:
        self._screen_follow(e)
        for s in list(self.sessions.values()):
            for c in self.registry.tiles(s.id):
                if c["entity"] == e.entity_id:
                    s.send(E.state_msg(e.entity_id, e, c))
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
            try:
                await self.act(entity_id, m.get("a"), m.get("v"))
            except Exception as err:      # backend or mapping: tell the display, undo its guess
                log.warning("%s: %s %s failed: %s", s.id, entity_id, m.get("a"), err)
                s.send({"t": "error", "msg": E.clip(str(err), 80)})
                cfg = next(c for c in self.registry.tiles(s.id) if c["entity"] == entity_id)
                s.send(E.state_msg(entity_id, self.backend.get(entity_id), cfg))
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
        if which in (None, "", "all") or which == ["all"]:
            return list(self.sessions.values())
        wanted = {str(w).strip().casefold() for w in (which if isinstance(which, list) else [which])}
        out = []
        for display_id, s in self.sessions.items():
            d = self.registry.get(display_id) or {}
            names = {display_id.casefold(), (d.get("name") or "").casefold(),
                     (d.get("info", {}).get("name") or "").casefold()} - {""}
            if names & wanted:
                out.append(s)
        return out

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
        """An event from the house: had_alert, had_play or had_stop."""
        kind = data.pop("_event", "had_alert")
        try:
            if kind == "had_timer":
                self.timer(data)
            elif kind == "had_play":
                self.play(data)
            elif kind == "had_stop":
                self.stop(data)
            else:
                await self.alert(data)
        except ConfigError as err:
            log.warning("%s event: %s", kind, err)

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
        try:
            out = self.registry.set_settings(display_id, await request.json())
        except ValueError as err:
            return web.json_response({"error": str(err) if isinstance(err, ConfigError) else "send JSON"}, status=400)
        s = self.sessions.get(display_id)
        if s and s.proto >= 3:
            s.send({"t": "scr", **self.screen_msg(display_id)})
        self._admin_displays()
        return web.json_response(out)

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

    def update_offer(self, display_id: str) -> F.Image | None:
        info = self.registry.displays().get(display_id, {}).get("info", {})
        s = self.sessions.get(display_id)
        return self.firmware.offer(s.hello if s else info) if self.firmware else None

    def start_update(self, display_id: str) -> F.Image | None:
        """Tell a connected display to install the image offered to it."""
        s = self.sessions.get(display_id)
        img = self.update_offer(display_id)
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
        img = self.start_update(display_id)
        if not img:
            return web.json_response({"error": "no newer firmware for that display"}, status=409)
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
        web.get("/audio/{name}", hub.audio_get),
        web.get("/stream/{name}", hub.stream_get),
        web.post("/api/play", hub.api_play),
        web.post("/api/stop", hub.api_stop),
        web.post("/api/timer", hub.api_timer),
        web.get("/api/radio", hub.api_radio),
        web.put("/api/radio", hub.api_radio_put),
        web.put("/api/displays/{display_id}/settings", hub.api_display_settings),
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
        if hub.firmware and hub.fetch_firmware:
            asyncio.create_task(fetch_release(hub))
        yield
        refresher.cancel()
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
