"""Messages for the displays: a list on a Messages tile, and popups.

A message has a severity (info, notice, warning, critical). Each severity
has defaults, set on the admin page: whether it pops up, for how long,
whether it needs acknowledging, the sound, and whether it goes in the list.
A message can override any of them.

    {"text": "Garage door open", "severity": "warning"}
    {"id": "garage", "title": "Garage", "text": "Still open", "severity": "warning",
     "popup": true, "seconds": 0, "ack": true, "list": true, "sound": "chime",
     "expires": 3600, "displays": ["Kitchen"]}

`seconds` 0 keeps the popup up until someone acknowledges or dismisses it.
`expires` (seconds) takes the message away by itself. Sending a message with
the id of one already there replaces it (and asks for acknowledgement again).
Acknowledging on any display acknowledges it everywhere.

The hub keeps the last MAX_KEEP messages in messages.json beside the layouts.
"""
from __future__ import annotations

import json
import os
import re
import secrets
import tempfile
import time
from pathlib import Path

from .registry import ConfigError

SEVERITIES = ("info", "notice", "warning", "critical")
SOUNDS = ("chime", "doorbell", "alarm", "timer", "none")
DEFAULTS = {
    "info":     {"popup": False, "seconds": 10, "ack": False, "list": True, "sound": "none"},
    "notice":   {"popup": True,  "seconds": 15, "ack": False, "list": True, "sound": "chime"},
    "warning":  {"popup": True,  "seconds": 60, "ack": True,  "list": True, "sound": "chime"},
    "critical": {"popup": True,  "seconds": 0,  "ack": True,  "list": True, "sound": "alarm"},
}
MAX_KEEP = 100
MAX_TITLE = 31
MAX_TEXT = 139
MAX_SECONDS = 3600
ID = re.compile(r"^[A-Za-z0-9_.:-]{1,23}$")
# "warning: the garage is open": a severity in front of plain text (from a
# notify entity, which can only send the text).
PREFIX = re.compile(r"^\s*(?:\[(info|notice|warning|critical)\]\s*[:\-]?|(info|notice|warning|critical)\s*[:\-])\s*", re.I)


def _bool(v, name: str) -> bool:
    if isinstance(v, bool):
        return v
    if v in (0, 1):
        return bool(v)
    if isinstance(v, str) and v.lower() in ("true", "yes", "on", "1", "false", "no", "off", "0"):
        return v.lower() in ("true", "yes", "on", "1")
    raise ConfigError(f"{name} must be true or false")


def _int(v, name: str, lo: int, hi: int) -> int:
    try:
        n = int(v)
    except (TypeError, ValueError):
        raise ConfigError(f"{name} must be a whole number") from None
    if not lo <= n <= hi:
        raise ConfigError(f"{name} must be {lo} to {hi}")
    return n


def _clip(s, n: int) -> str:
    s = " ".join(str(s or "").split())
    return s if len(s) <= n else s[: n - 3] + "..."


def validate_defaults(data) -> dict:
    """Severity defaults from the admin page; unknown keys are refused."""
    if not isinstance(data, dict):
        raise ConfigError("defaults must be an object of severities")
    out = {k: dict(v) for k, v in DEFAULTS.items()}
    for sv, d in data.items():
        if sv not in SEVERITIES:
            raise ConfigError(f"no severity {sv!r}")
        if not isinstance(d, dict):
            raise ConfigError(f"{sv} must be an object")
        for k, v in d.items():
            if k in ("popup", "ack", "list"):
                out[sv][k] = _bool(v, f"{sv}.{k}")
            elif k == "seconds":
                out[sv][k] = _int(v, f"{sv}.seconds", 0, MAX_SECONDS)
            elif k == "sound":
                if v not in SOUNDS:
                    raise ConfigError(f"{sv}.sound must be one of {', '.join(SOUNDS)}")
                out[sv][k] = v
            else:
                raise ConfigError(f"{sv}: no setting {k!r}")
    return out


def parse_payload(payload: bytes | str) -> dict:
    """An MQTT payload (or a notify entity's text) as a message: JSON, or
    plain text with an optional severity in front."""
    text = payload.decode("utf-8", "replace") if isinstance(payload, (bytes, bytearray)) else str(payload)
    text = text.strip()
    if text.startswith("{"):
        try:
            data = json.loads(text)
        except ValueError:
            raise ConfigError("payload is not valid JSON") from None
        if not isinstance(data, dict):
            raise ConfigError("payload must be a JSON object")
        return data
    m = PREFIX.match(text)
    if m:
        return {"severity": (m.group(1) or m.group(2)).lower(), "text": text[m.end():]}
    return {"text": text}


class Messages:
    def __init__(self, path: str | Path | None) -> None:
        self.path = Path(path) if path else None
        self.items: dict[str, dict] = {}            # id -> message, oldest first
        self.defaults = {k: dict(v) for k, v in DEFAULTS.items()}
        self.presets = [dict(p) for p in PRESETS]
        if self.path and self.path.exists():
            try:
                data = json.loads(self.path.read_text())
                self.defaults = validate_defaults(data.get("defaults") or {})
                if data.get("presets") is not None:
                    self.presets = validate_presets(data["presets"])
                for m in data.get("messages") or []:
                    if isinstance(m, dict) and m.get("id"):
                        self.items[m["id"]] = m
            except (OSError, ValueError, ConfigError):
                pass                                # a bad file: start empty

    def _save(self) -> None:
        if not self.path:
            return
        self.path.parent.mkdir(parents=True, exist_ok=True)
        fd, tmp = tempfile.mkstemp(dir=self.path.parent, prefix=".messages-")
        with os.fdopen(fd, "w") as f:
            json.dump({"defaults": self.defaults, "presets": self.presets, "messages": list(self.items.values())}, f,
                      indent=1, ensure_ascii=False)
        os.replace(tmp, self.path)

    def set_presets(self, data) -> list[dict]:
        self.presets = validate_presets(data)
        self._save()
        return self.presets

    def preset(self, key: str) -> dict | None:
        return next((p for p in self.presets if p["key"] == key), None)

    def set_defaults(self, data) -> dict:
        self.defaults = validate_defaults(data)
        self._save()
        return self.defaults

    def add(self, data: dict, source: str = "api", tz=None) -> dict:
        """A new message (or a replacement for one with the same id), with the
        severity's defaults filled in. A sign (type "sign") has its own
        defaults: no popup, not in the list, no sound. Raises ConfigError."""
        if not isinstance(data, dict):
            raise ConfigError("a message must be an object")
        if data.get("preset"):
            # A ready-made sign: its style, title and text, unless given.
            p = self.preset(str(data["preset"]).lower())
            if not p:
                raise ConfigError(f"no ready-made sign {data['preset']!r}: "
                                  f"{', '.join(x['key'] for x in self.presets)}")
            data = {"type": "sign", "id": f"sign-{p['key']}", "style": p["style"], "title": p["title"],
                    "text": p["text"], **{k: v for k, v in data.items() if k != "preset"}}
        kind = str(data.get("type") or "message").lower()
        if kind not in ("message", "sign"):
            raise ConfigError("type must be message or sign")
        text = data.get("text", data.get("message"))
        title = data.get("title")
        if not text and not title and kind == "message":
            raise ConfigError("a message needs text or a title")
        sv = str(data.get("severity") or "info").lower()
        if sv not in SEVERITIES:
            raise ConfigError(f"severity must be one of {', '.join(SEVERITIES)}")
        d = self.defaults[sv]
        if kind == "sign":
            d = {"popup": False, "seconds": 0, "ack": False, "list": False, "sound": "none"}
        mid = data.get("id")
        if mid is None or mid == "":
            mid = secrets.token_hex(4)
        mid = str(mid)
        if not ID.match(mid):
            raise ConfigError("id: up to 23 letters, digits, _ . : -")
        sound = str(data.get("sound", d["sound"]) or "none").lower()
        if sound not in SOUNDS:
            raise ConfigError(f"sound must be one of {', '.join(SOUNDS)}")
        displays = data.get("displays", data.get("display"))
        if displays in (None, "", "all", ["all"]):
            displays = None
        elif isinstance(displays, str):
            displays = [x.strip() for x in displays.split(",") if x.strip()]
        elif isinstance(displays, list):
            displays = [str(x).strip() for x in displays if str(x).strip()]
        else:
            raise ConfigError("displays must be a name, an id or a list of them")
        now = time.time()
        expires = data.get("expires")
        sign = sign_fields(data, now, tz) if kind == "sign" else None
        if sign:
            title = title or sign["sign_title"]
            if not title and not text and not sign["lines"]:
                raise ConfigError("a sign needs a title or some text")
        m = {
            "id": mid,
            "type": kind,
            "title": _clip(title, MAX_TITLE),
            "text": _clip(text, MAX_TEXT),
            "severity": sv,
            # Speech goes with the popup, so a message to be spoken pops up
            # unless told not to (an info message would otherwise be silent).
            "popup": _bool(data.get("popup", True if _bool(data.get("speak", False), "speak") else d["popup"]), "popup"),
            "seconds": _int(data.get("seconds", d["seconds"]), "seconds", 0, MAX_SECONDS),
            "ack": _bool(data.get("ack", d["ack"]), "ack"),
            "list": _bool(data.get("list", d["list"]), "list"),
            "sound": sound,
            "volume": _int(data.get("volume", 100), "volume", 0, 100),
            "speak": _bool(data.get("speak", False), "speak"),
            "displays": displays,
            "source": _clip(data.get("source") or source, 31),
            "ts": now,
            "expires": now + _int(expires, "expires", 1, 30 * 86400) if expires not in (None, "", 0) else None,
            "acked": None,
            "acked_by": None,
        }
        if sign:
            m.update(sign)
            if sign["ends"] and not m["expires"]:
                m["expires"] = sign["ends"]          # gone from the store when it ends
        self.items.pop(mid, None)                   # a replacement goes to the end, unacknowledged
        self.items[mid] = m
        while len(self.items) > MAX_KEEP:
            del self.items[next(iter(self.items))]
        self._save()
        return m

    def get(self, mid: str) -> dict | None:
        return self.items.get(mid)

    def ack(self, mid: str, by: str) -> dict | None:
        """Acknowledge; None if there is no such message. Acknowledging twice
        keeps the first."""
        m = self.items.get(mid)
        if m and not m["acked"]:
            m["acked"], m["acked_by"] = time.time(), _clip(by, 31)
            self._save()
        return m

    def remove(self, mid: str) -> dict | None:
        m = self.items.pop(mid, None)
        if m:
            self._save()
        return m

    def clear(self, acked_only: bool = False) -> list[dict]:
        gone = [m for m in self.items.values() if m["acked"] or not acked_only]
        for m in gone:
            del self.items[m["id"]]
        if gone:
            self._save()
        return gone

    def expire(self, now: float | None = None) -> list[dict]:
        now = now or time.time()
        gone = [m for m in self.items.values() if m["expires"] and m["expires"] <= now]
        for m in gone:
            del self.items[m["id"]]
        if gone:
            self._save()
        return gone

    def unacked(self) -> list[dict]:
        return [m for m in self.items.values() if m["ack"] and not m["acked"]]

    def all(self) -> list[dict]:
        """Newest first."""
        return list(reversed(self.items.values()))


# ---------------------------------------------------------------- signs
#
# A sign is a message of type "sign": a big formatted notice ("QUIET - ON
# AIR") that stays while it is on, full screen or as a banner, from `from`
# until `until` (or until cleared). It is not in the list and needs no
# acknowledging, unless asked.

STYLES = {
    "on_air":  {"bg": "#7a0b0b", "fg": "#ffffff", "accent": "#ff3b30", "pulse": True,  "title": "ON AIR"},
    "quiet":   {"bg": "#1a237e", "fg": "#ffffff", "accent": "#8c9eff", "pulse": False, "title": "QUIET PLEASE"},
    "info":    {"bg": "#0d3c78", "fg": "#ffffff", "accent": "#64b5f6", "pulse": False, "title": ""},
    "warning": {"bg": "#8a4b00", "fg": "#ffffff", "accent": "#ffb74d", "pulse": False, "title": ""},
    "success": {"bg": "#1b5e20", "fg": "#ffffff", "accent": "#81c784", "pulse": False, "title": ""},
    "dark":    {"bg": "#111315", "fg": "#ffffff", "accent": "#9e9e9e", "pulse": False, "title": ""},
    "call":    {"bg": "#3b0f5c", "fg": "#ffffff", "accent": "#e07bff", "pulse": False, "title": "ON A CALL"},
    "focus":   {"bg": "#003d36", "fg": "#ffffff", "accent": "#4fe3c1", "pulse": False, "title": "FOCUSING"},
    "grumpy":  {"bg": "#2b1a12", "fg": "#ffffff", "accent": "#ff8a00", "pulse": False, "title": "GRUMPY"},
}

# Ready-made signs: what the Signs tile offers and what {"preset": key}
# fills in. Editable on the admin page (kept in messages.json).
PRESETS = [
    {"key": "onair",   "label": "On air",          "style": "on_air",  "title": "ON AIR",
     "text": "Recording in progress\nPlease keep it quiet until {until}"},
    {"key": "call",    "label": "On a call",       "style": "call",    "title": "ON A CALL",
     "text": "Please keep it down\nuntil {until}"},
    {"key": "focus",   "label": "Trying to focus", "style": "focus",   "title": "TRYING TO FOCUS",
     "text": "Please don't interrupt\nunless it's urgent"},
    {"key": "grumpy",  "label": "Grumpy",          "style": "grumpy",  "title": "GRUMPY",
     "text": "Do not enter\n[orange]Seriously.[/]"},
    {"key": "dnd",     "label": "Do not disturb",  "style": "warning", "title": "DO NOT DISTURB",
     "text": "until {until}"},
    {"key": "meeting", "label": "In a meeting",    "style": "info",    "title": "IN A MEETING",
     "text": "Back at {until}"},
    {"key": "quiet",   "label": "Quiet please",    "style": "quiet",   "title": "QUIET PLEASE",
     "text": "Someone is sleeping"},
    {"key": "away",    "label": "Back soon",       "style": "dark",    "title": "BACK SOON",
     "text": "Back at {until}"},
    {"key": "welcome", "label": "Welcome",         "style": "success", "title": "WELCOME",
     "text": "Come on in"},
]
MAX_PRESETS = 12
PRESET_KEY = re.compile(r"^[a-z0-9_]{1,15}$")


def validate_presets(data) -> list[dict]:
    if not isinstance(data, list):
        raise ConfigError("presets must be a list")
    if len(data) > MAX_PRESETS:
        raise ConfigError(f"at most {MAX_PRESETS} ready-made signs")
    out, keys = [], set()
    for i, p in enumerate(data):
        if not isinstance(p, dict):
            raise ConfigError(f"sign {i + 1} is not an object")
        key = str(p.get("key") or "").strip().lower()
        if not PRESET_KEY.match(key) or key in keys:
            raise ConfigError(f"sign {i + 1}: a short unique key (letters, digits, _)")
        keys.add(key)
        style = str(p.get("style") or "info")
        if style not in STYLES:
            raise ConfigError(f"{key}: style must be one of {', '.join(STYLES)}")
        label = _clip(p.get("label") or key, 23)
        out.append({"key": key, "label": label, "style": style,
                    "title": _clip(p.get("title") or "", MAX_TITLE),
                    "text": "\n".join(str(p.get("text") or "").split("\n")[:MAX_LINES])[:250]})
    return out
COLOURS = {"red": "#ff3b30", "orange": "#ff9500", "yellow": "#ffcc00", "green": "#34c759", "teal": "#30b0c7",
           "blue": "#0a84ff", "purple": "#bf5af2", "pink": "#ff2d55", "white": "#ffffff", "grey": "#9e9e9e",
           "gray": "#9e9e9e", "black": "#000000"}
SIZES = {"small": 0, "s": 0, "body": 1, "normal": 1, "m": 2, "medium": 2, "large": 3, "l": 3, "big": 3,
         "huge": 4, "xl": 4}
MAX_LINES = 4
MAX_LINE = 63
HEX = re.compile(r"^#?[0-9a-fA-F]{6}$")
CLOCK = re.compile(r"^(\d{1,2}):(\d\d)$")


def colour(v, name: str) -> str:
    v = str(v).strip().lower()
    v = COLOURS.get(v, v)
    if not HEX.match(v):
        raise ConfigError(f"{name}: a colour is a name ({', '.join(sorted(COLOURS))}) or #rrggbb")
    return "#" + v.lstrip("#")


def markup(text: str) -> str:
    """[red]word[/] -> [#ff3b30]word[/]: the displays know only #rrggbb."""
    def sub(m):
        try:
            return "[" + colour(m.group(1), "text") + "]"
        except ConfigError:
            return m.group(0)
    return re.sub(r"\[([#a-zA-Z0-9]+)\]", sub, text)


def when(v, now: float, tz, roll: bool) -> float:
    """A time: "15:30" (today; tomorrow if roll and already past), an ISO
    date-time, or a Unix time."""
    import datetime as dt
    if isinstance(v, (int, float)) and not isinstance(v, bool):
        return float(v)
    s = str(v).strip()
    m = CLOCK.match(s)
    if m:
        h, mi = int(m.group(1)), int(m.group(2))
        if h > 23 or mi > 59:
            raise ConfigError(f"{s} is not a time of day")
        d = dt.datetime.fromtimestamp(now, tz).replace(hour=h, minute=mi, second=0, microsecond=0)
        t = d.timestamp()
        return t + 86400 if roll and t <= now else t
    try:
        d = dt.datetime.fromisoformat(s.replace("Z", "+00:00"))
    except ValueError:
        raise ConfigError(f"{s!r}: give a time as 15:30, 2026-12-10T15:30 or a Unix time") from None
    if d.tzinfo is None:
        d = d.replace(tzinfo=tz)
    return d.timestamp()


def clock_text(t: float | None, tz, now: float | None = None) -> str:
    """15:30 today, else Fri 15:30."""
    import datetime as dt
    if not t:
        return ""
    d = dt.datetime.fromtimestamp(t, tz)
    today = dt.datetime.fromtimestamp(now or time.time(), tz).date()
    hm = d.strftime("%H:%M")
    return hm if d.date() == today else d.strftime("%a ") + hm


def sign_fields(data: dict, now: float, tz) -> dict:
    """The parts of a sign beyond a message's: style, colours, lines, layout
    and its time frame."""
    style = str(data.get("style") or "info").lower()
    if style not in STYLES:
        raise ConfigError(f"style must be one of {', '.join(STYLES)}")
    st = STYLES[style]
    layout = str(data.get("layout") or "full").lower()
    if layout not in ("full", "banner"):
        raise ConfigError("layout must be full or banner")
    starts = when(data["from"], now, tz, roll=False) if data.get("from") not in (None, "") else now
    ends = None
    if data.get("until") not in (None, ""):
        ends = when(data["until"], max(now, starts), tz, roll=True)
    elif data.get("minutes") not in (None, ""):
        ends = starts + _int(data["minutes"], "minutes", 1, 7 * 24 * 60) * 60
    if ends is not None and ends <= starts:
        raise ConfigError("until must be after from")
    subs = {"until": clock_text(ends, tz, now), "from": clock_text(starts, tz, now)}

    def fill(s: str) -> str:
        for k, v in subs.items():
            s = s.replace("{" + k + "}", v)
        return s
    lines = data.get("lines")
    if lines is None:
        text = data.get("text", data.get("message")) or ""
        lines = str(text).split("\n") if text else []
        if ends is None:            # "until {until}" with no end: leave the line out
            lines = [x for x in lines if "{until}" not in x]
    if not isinstance(lines, list):
        raise ConfigError("lines must be a list")
    out = []
    for i, ln in enumerate(lines[:MAX_LINES]):
        if isinstance(ln, str):
            ln = {"text": ln}
        if not isinstance(ln, dict):
            raise ConfigError("each line is text or {text, size, colour, align}")
        size = str(ln.get("size") or ("large" if i == 0 and not (data.get("title") or st["title"]) else "medium")).lower()
        if size not in SIZES:
            raise ConfigError(f"size must be one of small, body, medium, large, huge")
        align = str(ln.get("align") or "center").lower()
        if align not in ("left", "center", "right"):
            raise ConfigError("align must be left, center or right")
        c = ln.get("colour", ln.get("color"))
        t = markup(fill(str(ln.get("text") or "")))
        if len(t) > MAX_LINE:
            t = t[: MAX_LINE - 3] + "..."
        out.append({"text": t, "size": SIZES[size], "align": align, "colour": colour(c, "line colour") if c else None})
    title = data.get("title")
    title = st["title"] if title is None else title
    return {
        "style": style, "layout": layout,
        "sign_title": _clip(fill(str(title or "")), MAX_TITLE),
        "lines": out,
        "bg": colour(data.get("bg") or st["bg"], "bg"),
        "fg": colour(data.get("fg") or st["fg"], "fg"),
        "accent": colour(data.get("accent") or st["accent"], "accent"),
        "pulse": _bool(data.get("pulse", st["pulse"]), "pulse"),
        "starts": starts, "ends": ends,
    }


def active_sign(m: dict, now: float) -> bool:
    return m.get("type") == "sign" and m["starts"] <= now and (not m["ends"] or now < m["ends"])
