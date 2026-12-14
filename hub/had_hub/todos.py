"""To-do lists for to-do tiles: schoolwork, chores, shopping.

Two kinds of list:

- Home Assistant's own todo.* entities (Local To-do, Google Tasks, Todoist,
  CalDAV, ...), read with todo.get_items and ticked with todo.update_item.
- Lists pushed by a service outside Home Assistant (docs/todo-service.md):
  over MQTT (had/todo/<id>, retained) or PUT /api/todos/push/<id>, the whole
  list each time. Each becomes an entity todo.had_<id>. A tick on a display
  goes back as an event (had/todo/<id>/event, and Home Assistant's
  had_todo), and the service sends the list again.

An item as the hub keeps it: {"id", "t" (title), "due" (Unix time or None),
"allday", "st" ("open", "done", "checking"), "p" (priority 0/1), "notes",
"who", "done_at"}.

A tick shows on the displays at once. The hub keeps it over what the list
says until the list has caught up: for a pushed list, one whose rev is
above the rev the tick was made on, for at most TICK_HOLD seconds; for a
Home Assistant list, until it reads back with that status, for at most
TICK_HOLD seconds.
"""
from __future__ import annotations

import datetime as dt
import hashlib
import json
import logging
import os
import re
import tempfile
import time
from pathlib import Path

from .calendars import clip, parse_when, zone
from .entities import EntityState
from .registry import ConfigError

log = logging.getLogger(__name__)

PUSHED = "todo.had_"
FETCH_EVERY = 300               # seconds a Home Assistant list is kept
TICK_HOLD = 600                 # seconds a tick is kept over the list
MAX_ITEMS = 100                 # a pushed list
MAX_TITLE = 60
MAX_NOTES = 200
MAX_ID = 36                     # longer item ids go to displays as a hash
STATUSES = ("open", "done", "checking")
NAME = re.compile(r"^[a-z0-9_]{1,24}$")


def list_key(name: str) -> str:
    key = re.sub(r"[^a-z0-9_]", "_", str(name).strip().lower()).strip("_")
    if not NAME.match(key or "-"):
        raise ConfigError("a list name: up to 24 letters, digits and _")
    return key


SAFE_ID = re.compile(r"^[A-Za-z0-9_.:@+-]{1,%d}$" % MAX_ID)


def short_id(item_id: str) -> str:
    """The id a display gets for an item (and sends back): the item's own,
    or a hash of it when it is long or has other characters."""
    return item_id if SAFE_ID.match(item_id) else hashlib.sha1(item_id.encode()).hexdigest()[:16]


def normalize(it: dict, tz) -> dict | None:
    """An item from a pushed list (docs/todo-service.md) or from Home
    Assistant's todo.get_items (uid, summary, status needs_action/completed,
    due, description)."""
    if not isinstance(it, dict):
        return None
    iid = str(it.get("id") or it.get("uid") or "").strip()
    title = it.get("title") or it.get("summary") or it.get("t")
    if not iid or not title:
        return None
    st = str(it.get("status") or "open").lower()
    st = {"needs_action": "open", "completed": "done", "complete": "done"}.get(st, st)
    if st not in STATUSES:
        st = "open"
    due = parse_when(it.get("due"), tz) if it.get("due") not in (None, "") else None
    done_at = parse_when(it.get("done_at"), tz) if it.get("done_at") else None
    try:
        prio = 1 if int(it.get("priority") or 0) > 0 else 0
    except (TypeError, ValueError):
        prio = 0
    return {"id": iid[:200], "t": clip(title, MAX_TITLE), "st": st, "p": prio,
            "due": due[0] if due else None, "allday": bool(due and due[1]),
            "notes": clip(it.get("notes") or it.get("description") or "", MAX_NOTES),
            "who": clip(it.get("assignee") or "", 24),
            "done_at": done_at[0] if done_at else None}


def order(items: list[dict]) -> list[dict]:
    """Open (and checking) items first, by due date, important first among
    equals, those with no date after; then done ones, newest first."""
    def key(it):
        if it["st"] == "done":
            return (1, -(it.get("done_at") or 0), it["t"])
        due = it["due"]
        if due is not None and it["allday"]:
            due += 86399            # a date is due by the end of that day
        return (0, due if due is not None else float("inf"), -it["p"], it["t"])
    return sorted(items, key=key)


class Todos:
    def __init__(self, path: str | Path | None, tz_name=lambda: None) -> None:
        self.path = Path(path) if path else None
        self.tz_name = tz_name
        self.pushed: dict[str, dict] = {}       # entity id -> {"name", "owner", "rev", "items"}
        self._cache: dict[str, tuple[float, list[dict]]] = {}
        self._ticks: dict[tuple[str, str], dict] = {}   # (entity, item id) -> {"st", "rev", "at"}
        if self.path and self.path.exists():
            try:
                data = json.loads(self.path.read_text())
                self.pushed = {k: v for k, v in (data.get("pushed") or {}).items() if k.startswith(PUSHED)}
            except (OSError, ValueError) as err:
                log.warning("todos file: %s", err)

    @property
    def tz(self):
        return zone(self.tz_name()) or dt.datetime.now().astimezone().tzinfo

    def _save(self) -> None:
        if not self.path:
            return
        self.path.parent.mkdir(parents=True, exist_ok=True)
        fd, tmp = tempfile.mkstemp(dir=self.path.parent, prefix=".todos-")
        with os.fdopen(fd, "w") as f:
            json.dump({"pushed": self.pushed}, f, indent=1, ensure_ascii=False)
        os.replace(tmp, self.path)

    # ------------------------------------------------------------ pushed lists

    def push(self, name: str, data) -> str:
        """Replace a pushed list. Returns its entity id."""
        key = list_key(name)
        if isinstance(data, list):
            data = {"items": data}
        if not isinstance(data, dict) or not isinstance(data.get("items", []), list):
            raise ConfigError('send {"name", "rev", "items": [...]} (docs/todo-service.md)')
        tz = self.tz
        items = [x for x in (normalize(it, tz) for it in data.get("items", [])[:MAX_ITEMS]) if x]
        try:
            rev = int(data.get("rev") or 0)
        except (TypeError, ValueError):
            rev = 0
        entity_id = PUSHED + key
        self.pushed[entity_id] = {"name": clip(data.get("name") or name, 31),
                                  "owner": clip(data.get("owner") or "", 24), "rev": rev, "items": items}
        # Ticks the service has now seen (a newer rev) give way to the list.
        for k in [k for k, t in self._ticks.items() if k[0] == entity_id and rev > t["rev"]]:
            del self._ticks[k]
        self._save()
        return entity_id

    def remove_pushed(self, entity_id: str) -> bool:
        gone = self.pushed.pop(entity_id, None) is not None
        if gone:
            self._save()
        return gone

    def pushed_state(self, entity_id: str) -> EntityState:
        """Like Home Assistant's todo entities: the state is how many are open."""
        c = self.pushed[entity_id]
        n = sum(1 for it in self._with_ticks(entity_id, c["items"]) if it["st"] != "done")
        return EntityState(entity_id, str(n), {"friendly_name": c["name"], "owner": c["owner"]})

    # ------------------------------------------------------------ items

    def invalidate(self, entity_id: str) -> None:
        self._cache.pop(entity_id, None)

    def _with_ticks(self, entity_id: str, items: list[dict]) -> list[dict]:
        now = time.time()
        for k in [k for k, t in self._ticks.items() if now - t["at"] > TICK_HOLD]:
            del self._ticks[k]
        out = []
        for it in items:
            t = self._ticks.get((entity_id, it["id"]))
            if t and t["st"] != it["st"]:
                it = dict(it, st=t["st"], done_at=t["at"] if t["st"] == "done" else None)
            elif t and entity_id not in self.pushed:
                del self._ticks[(entity_id, it["id"])]      # Home Assistant has caught up
            out.append(it)
        return out

    async def items(self, backend, entity_id: str) -> list[dict]:
        """A list's items, in display order, with ticks not yet seen applied."""
        if entity_id in self.pushed:
            raw = self.pushed[entity_id]["items"]
        else:
            now = time.time()
            cached = self._cache.get(entity_id)
            if not cached or now - cached[0] > FETCH_EVERY:
                tz = self.tz
                try:
                    got = await backend.todo_items(entity_id)
                    cached = (now, [x for x in (normalize(it, tz) for it in got) if x])
                except Exception as err:
                    log.warning("to-do list %s: %s", entity_id, err)
                    cached = cached or (now - FETCH_EVERY + 60, [])     # try again in a minute
                self._cache[entity_id] = cached
            raw = cached[1]
        return order(self._with_ticks(entity_id, raw))

    def find(self, entity_id: str, sid: str) -> dict | None:
        """An item by the id a display has for it."""
        src = self.pushed[entity_id]["items"] if entity_id in self.pushed else (self._cache.get(entity_id) or (0, []))[1]
        return next((it for it in src if short_id(it["id"]) == sid), None)

    def tick(self, entity_id: str, item_id: str, status: str) -> int:
        """Keep a tick made on a display. Returns the list's rev it was made on."""
        rev = self.pushed[entity_id]["rev"] if entity_id in self.pushed else 0
        self._ticks[(entity_id, item_id)] = {"st": status, "rev": rev, "at": time.time()}
        return rev
