"""The glance screen: pages of information a display cycles through while
nobody is using it (docs/glance.md).

The hub works the pages out; the display only draws them. From the entities
on a display's own pages it makes cards:

- by room (Home Assistant's areas): one card per room, its sensors as rows
  ("Living room  68.5 °F") and its lights and switches as small chips with a
  count ("3 of 7 on");
- by type: a card for temperatures, one for humidity, one for doors and
  windows, one for lights, one for switches, and so on.

The cards are packed into columns and pages to fit the screen, and sent as
one message:

    {"t": "glance", "on": 1, "s": 10, "idle": 120, "pg": [
        {"n": "Living room, Kitchen", "col": [[card, ...], [card, ...]]}]}
    card: {"h": "Living room", "ks": "2 of 5 on",
           "r": [{"n": "Temperature", "v": "68.5", "u": "°F", "l": 0, "i": 4}],
           "k": [{"n": "Chandelier", "o": 1, "i": 0}]}
`i` is the item's tile, counted through the layout's pages.
"""
from __future__ import annotations

import json
from collections import OrderedDict

from . import entities as E

MIN_PROTO = 10
DEFAULTS = {"on": False, "by": "room", "s": 10, "idle_min": 2}
GROUP_BY = ("room", "type")

# Sizes on the 320x240 grid the firmware scales from (ui.h): every display
# lays a page out on about the same logical size, so one budget fits all.
COLUMN_UNITS = 11.0         # rows a column holds
CARD_UNITS = 1.9            # a card's title, padding and the gap to the next
CHIP_LINE_UNITS = 1.3       # a line of chips
MAX_ROW_NAME = 22
MAX_CHIP_NAME = 14
MAX_TITLE = 40
MAX_PAGE_TITLE = 24         # what fits beside the turn button, the page number and the clock
MAX_PAGE_TITLE_NARROW = 16
MAX_PAGES = 8
MAX_BYTES_SMALL = 3000      # the 2.8" and 3.5" boards: no PSRAM
MAX_BYTES_LARGE = 12000

SWITCHABLE = {"light", "switch", "input_boolean", "fan", "cover", "lock", "siren", "humidifier"}
SKIP_DOMAINS = {"tool", "stock", "fx", "calendar", "todo", "media_player", "video", "scene", "script",
                "button", "input_button", "automation", "update"}

# Type mode: card titles, in the order they are shown.
TYPE_ORDER = ["Climate", "Temperature", "Humidity", "Air quality", "Doors & windows", "Motion",
              "Weather", "Lights", "Switches", "Fans", "Covers", "Locks", "Sensors"]
AIR = {"carbon_dioxide", "carbon_monoxide", "pm25", "pm10", "pm1", "volatile_organic_compounds",
       "volatile_organic_compounds_parts", "aqi", "nitrogen_dioxide", "ozone"}
OPENINGS = {"door", "window", "garage_door", "opening"}
PRESENCE = {"motion", "occupancy", "presence"}


def settings(raw: dict | None) -> dict:
    """A display's glance settings, filled in and checked. Raises ValueError."""
    raw = raw or {}
    out = dict(DEFAULTS)
    if "on" in raw:
        out["on"] = bool(raw["on"])
    if raw.get("by") is not None:
        if raw["by"] not in GROUP_BY:
            raise ValueError("glance by must be room or type")
        out["by"] = raw["by"]
    for k, lo, hi in (("s", 3, 600), ("idle_min", 0, 240)):
        if raw.get(k) is not None:
            try:
                v = int(raw[k])
                out[k] = 0 if k == "s" and v == 0 else max(lo, min(hi, v))     # s 0: paused
            except (TypeError, ValueError):
                raise ValueError(f"glance {k} must be a number") from None
    return out


def kind_of(e: E.EntityState) -> str:
    """The type card an entity goes on."""
    d, dc = e.domain, e.attributes.get("device_class")
    if d == "climate":
        return "Climate"
    if d == "weather":
        return "Weather"
    if d == "light":
        return "Lights"
    if d in ("switch", "input_boolean", "siren", "humidifier"):
        return "Switches"
    if d == "fan":
        return "Fans"
    if d == "cover":
        return "Covers"
    if d == "lock":
        return "Locks"
    if dc == "temperature":
        return "Temperature"
    if dc == "humidity":
        return "Humidity"
    if dc in AIR:
        return "Air quality"
    if d == "binary_sensor" and dc in OPENINGS:
        return "Doors & windows"
    if d == "binary_sensor" and dc in PRESENCE:
        return "Motion"
    return "Sensors"


def _on(e: E.EntityState) -> bool:
    if e.domain == "cover":
        return e.state in ("open", "opening")
    if e.domain == "lock":
        return e.state != "locked"          # lit when it needs attention: unlocked
    return e.state == "on"


def _row(eid: str, e: E.EntityState, name: str, cfg: dict) -> dict:
    m = E.state_msg(eid, e, cfg)
    row = {"n": E.clip(name, MAX_ROW_NAME)}
    if e.domain == "climate":
        cur, unit = m.get("cur"), m.get("unit") or ""
        row["v"] = "--" if cur is None else (f"{cur:.1f}".rstrip("0").rstrip(".") if isinstance(cur, float) else str(cur))
        row["u"] = E.clip(unit, E.MAX_UNIT)
        mode = m.get("act") or m.get("mode") or ""
        if mode:
            row["x"] = E.clip(mode.replace("_", " "), 10)
    else:
        v = str(m.get("val", "--"))
        row["v"] = v[:1].upper() + v[1:] if v[:1].isalpha() else v
        if m.get("unit"):
            row["u"] = m["unit"]
        if e.domain == "weather" and m.get("txt"):
            row["x"] = E.clip(m["txt"], 14)
    lvl = m.get("lvl")
    if isinstance(lvl, int) and lvl > 0:
        row["l"] = lvl
    return row


def _items(tiles: list[dict], get) -> list[tuple[str, E.EntityState, str, dict]]:
    """(entity id, state, name, tile settings) for each entity the glance can show, once."""
    seen, out = set(), []
    for t in tiles:
        eid = t.get("entity", "")
        d = eid.split(".", 1)[0]
        if not eid or eid in seen or d in SKIP_DOMAINS:
            continue
        seen.add(eid)
        e = get(eid)
        if not e or not e.available:
            continue
        out.append((eid, e, t.get("name") or e.name, t))
    return out


SINGULAR = {"Temperature": "Temperature", "Humidity": "Humidity", "Air quality": "Air quality",
            "Doors & windows": "Door", "Motion": "Motion", "Climate": "Thermostat", "Weather": "Weather",
            "Lights": "Light", "Switches": "Switch", "Fans": "Fan", "Covers": "Cover", "Locks": "Lock",
            "Sensors": "Sensor"}


def _strip_room(name: str, room: str, e: E.EntityState) -> str:
    """'Living room chandelier' on the Living room card is 'Chandelier'; a
    sensor called just 'Living room' there is 'Temperature'."""
    if not room:
        return name
    if name.strip().lower() == room.lower():
        return SINGULAR[kind_of(e)]
    if name.lower().startswith(room.lower() + " "):
        rest = name[len(room) + 1:]
        return rest[:1].upper() + rest[1:]
    return name


def cards(tiles: list[dict], get, by: str = "room", index: dict | None = None) -> list[dict]:
    """The cards, in order, from a display's tiles. `get` gives an entity's
    state; `index` each entity's place among the layout's tiles, so a tap on
    a reading or a chip can open its tile."""
    index = index or {}
    groups: "OrderedDict[str, list]" = OrderedDict()
    for eid, e, name, t in _items(tiles, get):
        key = (e.attributes.get("area") or "Other") if by == "room" else kind_of(e)
        groups.setdefault(key, []).append((eid, e, name, t))
    if by == "type":
        groups = OrderedDict(sorted(groups.items(), key=lambda kv: TYPE_ORDER.index(kv[0])))
    else:                           # rooms in the order they first appear; "Other" last
        if "Other" in groups:
            groups.move_to_end("Other")
    out = []
    for title, members in groups.items():
        card: dict = {"h": E.clip(title, MAX_TITLE)}
        rows = []
        chips = []
        n_on = n_sw = n_unlocked = n_locks = 0
        for eid, e, name, t in members:
            label = _strip_room(name, title, e) if by == "room" and title != "Other" else name
            if e.domain in SWITCHABLE:
                on = _on(e)
                item = {"n": E.clip(label, MAX_CHIP_NAME), "o": 1 if on else 0}
                chips.append(item)
                if e.domain == "lock":
                    n_locks, n_unlocked = n_locks + 1, n_unlocked + on
                else:
                    n_sw, n_on = n_sw + 1, n_on + on
            else:
                item = _row(eid, e, label, t)
                rows.append(item)
            if eid in index:
                item["i"] = index[eid]
        if rows:
            card["r"] = rows
        if chips:
            card["k"] = chips
            parts = []
            if n_sw:
                parts.append(f"{n_on} of {n_sw} on")
            if n_locks:
                parts.append(f"{n_unlocked} unlocked" if n_unlocked else "locked")
            card["ks"] = ", ".join(parts)
        out.append(card)
    return out


def _chip_lines(chips: list[dict], width: float) -> int:
    """Lines a row of chips wraps to in a card `width` logical px wide."""
    lines, x = 1, 0.0
    for c in chips:
        w = 7.0 * len(c["n"]) + 18          # the chip's text and padding, at 12 px
        if x and x + w > width:
            lines, x = lines + 1, 0.0
        x += w + 4
    return lines


def _units(card: dict, width: float) -> float:
    u = CARD_UNITS + len(card.get("r", []))
    if card.get("k"):
        u += CHIP_LINE_UNITS * _chip_lines(card["k"], width)
    return u


def _split(card: dict, width: float) -> list[dict]:
    """A card too tall for a column, as several that fit. The later parts
    are titled "<title> (more)"; each keeps the card's on/off summary."""
    if _units(card, width) <= COLUMN_UNITS:
        return [card]
    parts: list[dict] = []
    cur: dict = {"h": card["h"]}
    for key in ("r", "k"):
        for item in card.get(key, []):
            trial = {**cur, key: cur.get(key, []) + [item]}
            if (cur.get("r") or cur.get("k")) and _units(trial, width) > COLUMN_UNITS:
                parts.append(cur)
                cur = {"h": card["h"] + " (more)", key: [item]}
            else:
                cur = trial
    parts.append(cur)
    for p in parts:
        if p.get("k") and card.get("ks"):
            p["ks"] = card["ks"]
    return parts


def _page_title(titles: list[str], limit: int = MAX_PAGE_TITLE) -> str:
    """'Kitchen, Garage', or 'Kitchen, Garage +2' when they don't all fit."""
    for n in range(len(titles), 0, -1):
        t = ", ".join(titles[:n]) + (f" +{len(titles) - n}" if n < len(titles) else "")
        if len(t.encode()) <= limit:
            return t
    return E.clip(titles[0], limit) if titles else ""


def layout(all_cards: list[dict], w: int, h: int) -> list[dict]:
    """Pack cards into pages of columns for a w x h screen."""
    s = min(w / 320.0, h / 240.0) or 1.0
    logical_w = w / s
    ncols = 2 if logical_w >= 350 else 1
    col_w = (logical_w - 16 - 6 * (ncols - 1)) / ncols - 12
    pages: list[dict] = []
    cols: list[list] = [[]]
    used = 0.0
    for card in all_cards:
        for part in _split(card, col_w):
            u = _units(part, col_w)
            if cols[-1] and used + u > COLUMN_UNITS:
                if len(cols) == ncols:
                    pages.append({"col": cols})
                    cols = [[]]
                else:
                    cols.append([])
                used = 0.0
            cols[-1].append(part)
            used += u
    if cols[-1]:
        pages.append({"col": cols})
    for p in pages:
        titles = list(OrderedDict.fromkeys(c["h"].replace(" (more)", "") for col in p["col"] for c in col))
        p["n"] = _page_title(titles, MAX_PAGE_TITLE if ncols > 1 else MAX_PAGE_TITLE_NARROW)
    return pages[:MAX_PAGES]


def message(tiles: list[dict], get, cfg: dict, info: dict, index: dict | None = None) -> dict:
    """The glance message for a display: its settings and its pages."""
    cfg = settings(cfg)
    msg = {"t": "glance", "on": 1 if cfg["on"] else 0, "s": cfg["s"], "idle": cfg["idle_min"] * 60}
    if not cfg["on"]:
        msg["pg"] = []
        return msg
    w, h = int(info.get("w") or 320), int(info.get("h") or 240)
    pages = layout(cards(tiles, get, cfg["by"], index), w, h)
    limit = MAX_BYTES_LARGE if E.is_large(info) else MAX_BYTES_SMALL
    while pages and len(json.dumps({**msg, "pg": pages}, ensure_ascii=False).encode()) > limit:
        pages.pop()
    msg["pg"] = pages
    return msg


def entity_ids(tiles: list[dict]) -> set[str]:
    return {t.get("entity", "") for t in tiles} - {""}
