"""Calendars for calendar tiles, and signs that follow them.

Two kinds of calendar:

- Home Assistant's own calendar.* entities (Google, CalDAV/iCloud, Office
  365, Local Calendar, ...), read with calendar.get_events.
- Calendars pushed to the hub by something outside Home Assistant: over
  MQTT (had/calendar/<name>) or PUT /api/calendars/push/<name>, a list of
  events. Each becomes an entity calendar.had_<name> that tiles can show.

An event, in or out: {"start", "end", "summary" (or "title"), "location"}.
start and end are ISO date-times ("2026-12-10T15:00:00-08:00"; without an
offset, the house's time zone), dates ("2026-12-10": all day), Google's
{"dateTime"} / {"date"}, or Unix times.

Rules turn a calendar into signs: while an event whose title contains the
rule's text is on, its sign shows, until the event ends.
"""
from __future__ import annotations

import datetime as dt
import json
import logging
import os
import re
import tempfile
import time
from pathlib import Path

from .entities import EntityState
from .registry import ConfigError

log = logging.getLogger(__name__)

PUSHED = "calendar.had_"
FETCH_EVERY = 300               # seconds a fetched calendar is kept
WINDOW_BEFORE = 86400           # what is fetched: from a day back ...
WINDOW_DAYS = 8                 # ... to a week and a day ahead
MAX_PUSHED_EVENTS = 200
MAX_RULES = 12
MAX_TITLE = 47
MAX_LOCATION = 31
NAME = re.compile(r"^[a-z0-9_]{1,24}$")


def zone(name: str | None):
    try:
        import zoneinfo
        return zoneinfo.ZoneInfo(name) if name else None
    except Exception:
        return None


def midnight(t: float, tz) -> float:
    d = dt.datetime.fromtimestamp(t, tz).replace(hour=0, minute=0, second=0, microsecond=0)
    return d.timestamp()


def parse_when(v, tz) -> tuple[float, bool] | None:
    """(Unix time, all day) from the forms an event's start or end come in."""
    if isinstance(v, dict):
        v = v.get("dateTime") or v.get("date_time") or v.get("date")
    if isinstance(v, (int, float)) and not isinstance(v, bool):
        return float(v), False
    if not isinstance(v, str) or not v.strip():
        return None
    s = v.strip()
    if re.fullmatch(r"\d{4}-\d\d-\d\d", s):
        d = dt.datetime.fromisoformat(s).replace(tzinfo=tz)
        return d.timestamp(), True
    try:
        d = dt.datetime.fromisoformat(s.replace("Z", "+00:00"))
    except ValueError:
        return None
    if d.tzinfo is None:
        d = d.replace(tzinfo=tz)
    return d.timestamp(), False


def clip(s, n: int) -> str:
    s = " ".join(str(s or "").split())
    return s if len(s) <= n else s[: n - 3] + "..."


def normalize(ev: dict, tz, cal: str = "") -> dict | None:
    """An event as the hub keeps it: s, e (Unix), t, loc, allday, cal."""
    if not isinstance(ev, dict):
        return None
    start = parse_when(ev.get("start"), tz)
    if not start:
        return None
    end = parse_when(ev.get("end"), tz)
    s, allday = start
    e = end[0] if end else s + (86400 if allday else 3600)
    if e <= s:
        e = s + (86400 if allday else 60)
    return {"s": s, "e": e, "allday": allday, "cal": cal,
            "t": clip(ev.get("summary") or ev.get("title") or ev.get("t") or "(no title)", MAX_TITLE),
            "loc": clip(ev.get("location") or ev.get("loc") or "", MAX_LOCATION)}


def validate_rules(rules) -> list[dict]:
    if not isinstance(rules, list):
        raise ConfigError("rules must be a list")
    if len(rules) > MAX_RULES:
        raise ConfigError(f"at most {MAX_RULES} rules")
    out = []
    for i, r in enumerate(rules):
        if not isinstance(r, dict) or not str(r.get("calendar", "")).startswith("calendar."):
            raise ConfigError(f"rule {i + 1}: pick a calendar")
        out.append({"calendar": r["calendar"], "match": str(r.get("match") or "")[:40],
                    "style": str(r.get("style") or "on_air"), "title": str(r.get("title") or "")[:31],
                    "text": str(r.get("text") or "{title}\nuntil {until}")[:200],
                    "layout": "banner" if r.get("layout") == "banner" else "full",
                    "displays": r.get("displays") or None})
    return out


class Calendars:
    def __init__(self, path: str | Path | None, tz_name=lambda: None) -> None:
        self.path = Path(path) if path else None
        self.tz_name = tz_name
        self.pushed: dict[str, dict] = {}       # entity id -> {"name", "events"}
        self.rules: list[dict] = []
        self._cache: dict[str, tuple[float, list[dict]]] = {}
        if self.path and self.path.exists():
            try:
                data = json.loads(self.path.read_text())
                self.pushed = {k: v for k, v in (data.get("pushed") or {}).items() if k.startswith(PUSHED)}
                self.rules = validate_rules(data.get("rules") or [])
            except (OSError, ValueError, ConfigError) as err:
                log.warning("calendars file: %s", err)

    @property
    def tz(self):
        return zone(self.tz_name()) or dt.datetime.now().astimezone().tzinfo

    def _save(self) -> None:
        if not self.path:
            return
        self.path.parent.mkdir(parents=True, exist_ok=True)
        fd, tmp = tempfile.mkstemp(dir=self.path.parent, prefix=".calendars-")
        with os.fdopen(fd, "w") as f:
            json.dump({"pushed": self.pushed, "rules": self.rules}, f, indent=1, ensure_ascii=False)
        os.replace(tmp, self.path)

    # ------------------------------------------------------------ pushed calendars

    def push(self, name: str, data) -> str:
        """Replace a pushed calendar's events. Returns its entity id."""
        key = re.sub(r"[^a-z0-9_]", "_", str(name).strip().lower()).strip("_")
        if not NAME.match(key or "-"):
            raise ConfigError("a calendar name: up to 24 letters, digits and _")
        title = None
        if isinstance(data, dict):
            title = data.get("name")
            data = data.get("events")
        if not isinstance(data, list):
            raise ConfigError("send a list of events, or {\"events\": [...]}")
        tz = self.tz
        events = [x for x in (normalize(ev, tz) for ev in data[:MAX_PUSHED_EVENTS]) if x]
        entity_id = PUSHED + key
        self.pushed[entity_id] = {"name": clip(title or name, 31), "events": events}
        self._cache.pop(entity_id, None)
        self._save()
        return entity_id

    def remove_pushed(self, entity_id: str) -> bool:
        gone = self.pushed.pop(entity_id, None) is not None
        if gone:
            self._save()
        return gone

    def pushed_state(self, entity_id: str, now: float | None = None) -> EntityState:
        """Like HA's calendar entities: on while an event is on, with it as
        the message."""
        now = now or time.time()
        c = self.pushed[entity_id]
        on = [e for e in c["events"] if e["s"] <= now < e["e"]]
        nxt = sorted((e for e in c["events"] if e["s"] > now), key=lambda e: e["s"])
        cur = on[0] if on else (nxt[0] if nxt else None)
        attrs = {"friendly_name": c["name"]}
        if cur:
            attrs.update(message=cur["t"], start_time=cur["s"], end_time=cur["e"], location=cur["loc"])
        return EntityState(entity_id, "on" if on else "off", attrs)

    # ------------------------------------------------------------ events

    def invalidate(self, entity_id: str) -> None:
        self._cache.pop(entity_id, None)

    async def events(self, backend, entity_id: str, start: float, end: float) -> list[dict]:
        """Events overlapping [start, end), oldest first. Home Assistant's are
        fetched for a week around today and kept FETCH_EVERY seconds."""
        if entity_id in self.pushed:
            evs = [dict(e, cal=entity_id) for e in self.pushed[entity_id]["events"]]
        else:
            now = time.time()
            cached = self._cache.get(entity_id)
            if not cached or now - cached[0] > FETCH_EVERY:
                tz = self.tz
                lo = midnight(now, tz) - WINDOW_BEFORE
                hi = lo + WINDOW_BEFORE + WINDOW_DAYS * 86400
                try:
                    raw = await backend.calendar_events(entity_id, lo, hi)
                    cached = (now, [x for x in (normalize(ev, tz, entity_id) for ev in raw) if x])
                    self._cache[entity_id] = cached
                except Exception as err:
                    log.warning("calendar %s: %s", entity_id, err)
                    cached = cached or (now - FETCH_EVERY + 60, [])     # try again in a minute
                    self._cache[entity_id] = cached
            evs = cached[1]
        out = [e for e in evs if e["e"] > start and e["s"] < end]
        return sorted(out, key=lambda e: (e["s"], not e["allday"], e["t"]))

    def set_rules(self, rules) -> list[dict]:
        self.rules = validate_rules(rules)
        self._save()
        return self.rules
