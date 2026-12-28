"""The Recent page (docs/recent.md): on each display, the tiles people use
most on that display, with recent use counting more.

The hub counts the actions a display sends (act: toggle, brightness, a
target temperature, play...), per display and entity. Each tap adds one to
an entity's score, and scores halve every HALF_LIFE, so something used a
lot last month gives way to what is used now.

The page does not move under a finger: its tiles change only once the
display has had no taps for QUIET seconds, and after the first few fill
it, at most every REORDER seconds. The order shown is saved, so a restart
does not reshuffle it.
"""

from __future__ import annotations

import json
import logging
import os
import tempfile
import time
from pathlib import Path

log = logging.getLogger(__name__)

HALF_LIFE = 7 * 24 * 3600       # a tap counts half as much a week later
QUIET = 120                     # no taps on the display for this long before the page changes
REORDER = 3600                  # a full page changes at most this often
SIZES = (0, 4, 6, 8, 12)        # tiles on the page; 0: what fits a screen
MAX_NAME = 15
DEFAULTS = {"on": False, "at": 0, "n": 0, "name": "Recent"}
MAX_ENTITIES = 60               # scores kept per display
MIN_PROTO = 11                  # firmware that takes a seventh page for it; older gets it within six


def settings(raw: dict | None) -> dict:
    """A display's Recent page settings, filled in and checked. Raises
    ValueError. `at` is where the page goes among the display's pages: 0
    first, 1 after the first page, ..., anything past the end last."""
    raw = raw or {}
    out = dict(DEFAULTS)
    if "on" in raw:
        out["on"] = bool(raw["on"])
    if raw.get("at") is not None:
        try:
            out["at"] = max(0, min(99, int(raw["at"])))
        except (TypeError, ValueError):
            raise ValueError("recent at must be a number") from None
    if raw.get("n") is not None:
        try:
            n = int(raw["n"])
        except (TypeError, ValueError):
            raise ValueError("recent n must be a number") from None
        if n not in SIZES:
            raise ValueError(f"recent n must be one of {', '.join(map(str, SIZES))}")
        out["n"] = n
    if raw.get("name") is not None:
        name = str(raw["name"]).strip()[:MAX_NAME]
        out["name"] = name or DEFAULTS["name"]
    return out


def page_size(n: int, large: bool) -> int:
    """Tiles on the page: the setting, or what one screen shows unshrunk."""
    return n or (8 if large else 4)


class Usage:
    """Per display: each entity's score, when someone last tapped, and the
    page as shown."""

    def __init__(self, path: str | Path | None) -> None:
        self.path = Path(path) if path else None
        # display -> {"s": {entity: [score, t]}, "last": t, "shown": [ids], "changed": t}
        self.d: dict[str, dict] = {}
        if self.path and self.path.exists():
            try:
                data = json.loads(self.path.read_text())
                self.d = {k: v for k, v in (data.get("displays") or {}).items() if isinstance(v, dict)}
            except (OSError, ValueError) as err:
                log.warning("recent file: %s", err)
        self._dirty = False

    def _of(self, display_id: str) -> dict:
        return self.d.setdefault(display_id, {"s": {}, "last": 0, "shown": [], "changed": 0})

    def save(self, force: bool = False) -> None:
        if not self.path or not (self._dirty or force):
            return
        self.path.parent.mkdir(parents=True, exist_ok=True)
        fd, tmp = tempfile.mkstemp(dir=self.path.parent, prefix=".recent-")
        with os.fdopen(fd, "w") as f:
            json.dump({"displays": self.d}, f, indent=1, ensure_ascii=False)
        os.replace(tmp, self.path)
        self._dirty = False

    @staticmethod
    def _decayed(score: float, t: float, now: float) -> float:
        return score * 0.5 ** (max(0.0, now - t) / HALF_LIFE)

    def record(self, display_id: str, entity_id: str, now: float | None = None) -> None:
        now = time.time() if now is None else now
        d = self._of(display_id)
        score, t = d["s"].get(entity_id, (0.0, now))
        d["s"][entity_id] = [round(self._decayed(score, t, now) + 1.0, 4), now]
        d["last"] = now
        if len(d["s"]) > MAX_ENTITIES:          # forget the least used
            keep = sorted(d["s"].items(), key=lambda kv: -self._decayed(kv[1][0], kv[1][1], now))[:MAX_ENTITIES]
            d["s"] = dict(keep)
        self._dirty = True

    def ranked(self, display_id: str, allowed: list[str], now: float | None = None) -> list[str]:
        """The display's used entities among `allowed`, most used first
        (ties: in `allowed`'s order)."""
        now = time.time() if now is None else now
        s = (self.d.get(display_id) or {}).get("s") or {}
        order = {e: i for i, e in enumerate(allowed)}
        used = [e for e in s if e in order]
        return sorted(used, key=lambda e: (-self._decayed(*s[e], now), order[e]))

    def shown(self, display_id: str) -> list[str]:
        return list((self.d.get(display_id) or {}).get("shown") or [])

    def update(self, display_id: str, allowed: list[str], size: int, now: float | None = None,
               force: bool = False) -> bool:
        """Change the page if it is due: the display has been quiet, and the
        page has room for something new or has not changed for REORDER.
        Returns whether it changed."""
        now = time.time() if now is None else now
        d = self._of(display_id)
        want = self.ranked(display_id, allowed, now)[:size]
        have = [e for e in d["shown"] if e in allowed][:size]
        if want == d["shown"]:
            return False
        if not force:
            if now - d["last"] < QUIET:
                return False
            # Something gone from the display, or room for more: now.
            # Otherwise (only a new order or a swap) at most every REORDER.
            if have == d["shown"] and len(have) >= min(size, len(want)) and now - d["changed"] < REORDER:
                return False
        d["shown"] = want
        d["changed"] = now
        self._dirty = True
        return True

    def forget(self, display_id: str) -> None:
        if self.d.pop(display_id, None) is not None:
            self._dirty = True
