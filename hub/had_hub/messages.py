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
    return s if len(s) <= n else s[: n - 1] + "…"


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
        if self.path and self.path.exists():
            try:
                data = json.loads(self.path.read_text())
                self.defaults = validate_defaults(data.get("defaults") or {})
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
            json.dump({"defaults": self.defaults, "messages": list(self.items.values())}, f,
                      indent=1, ensure_ascii=False)
        os.replace(tmp, self.path)

    def set_defaults(self, data) -> dict:
        self.defaults = validate_defaults(data)
        self._save()
        return self.defaults

    def add(self, data: dict, source: str = "api") -> dict:
        """A new message (or a replacement for one with the same id), with the
        severity's defaults filled in. Raises ConfigError."""
        if not isinstance(data, dict):
            raise ConfigError("a message must be an object")
        text = data.get("text", data.get("message"))
        title = data.get("title")
        if not text and not title:
            raise ConfigError("a message needs text or a title")
        sv = str(data.get("severity") or "info").lower()
        if sv not in SEVERITIES:
            raise ConfigError(f"severity must be one of {', '.join(SEVERITIES)}")
        d = self.defaults[sv]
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
        m = {
            "id": mid,
            "title": _clip(title, MAX_TITLE),
            "text": _clip(text, MAX_TEXT),
            "severity": sv,
            "popup": _bool(data.get("popup", d["popup"]), "popup"),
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
