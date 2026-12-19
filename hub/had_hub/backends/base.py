"""Where entity states come from and where service calls go.

A backend mirrors Home Assistant: it knows a set of entities (entity_id,
state, attributes), tells listeners when one changes, and carries out
service calls (domain, service, data). The mock backend fakes a house; the
Home Assistant backend holds a WebSocket to HA and forwards both ways.
"""
from __future__ import annotations

import logging
from typing import Callable

from ..entities import EntityState

log = logging.getLogger(__name__)

Listener = Callable[[EntityState], None]


class Backend:
    name = "base"

    def __init__(self) -> None:
        self._states: dict[str, EntityState] = {}
        self._listeners: list[Listener] = []

    async def start(self) -> None:
        pass

    async def stop(self) -> None:
        pass

    def states(self) -> dict[str, EntityState]:
        return self._states

    def get(self, entity_id: str) -> EntityState | None:
        return self._states.get(entity_id)

    def status(self) -> dict:
        """For the admin page: whether the backend can reach its house."""
        return {"connected": True, "detail": ""}

    def subscribe(self, listener: Listener) -> None:
        self._listeners.append(listener)

    async def call_service(self, domain: str, service: str, data: dict) -> None:
        raise NotImplementedError

    async def history(self, entity_id: str, start: float, end: float) -> list[tuple[float, float]]:
        """Numeric states of an entity between two times (Unix seconds), as
        (time, value), for graph tiles. Include the state in force at
        `start` if there is one. Non-numeric states are left out."""
        return []

    async def forecast(self, entity_id: str) -> list[dict]:
        """A weather entity's daily forecast, as Home Assistant's
        weather.get_forecasts returns it (datetime, condition, temperature,
        templow, ...). Empty if there is none."""
        return []

    def subscribe_alerts(self, listener: Callable[[dict], None]) -> None:
        """Call `listener(data)` for each event the house sends displays
        (Home Assistant: had_alert, had_message, had_play, had_stop, had_timer, had_video,
        had_video_stop; data["_event"] says
        which). Backends without events ignore it."""

    async def tts_wav(self, message: str, engine: str | None = None) -> bytes | None:
        """Speech for `message`: a 16 kHz, 16-bit mono WAV, or None if this
        backend cannot make speech."""
        return None

    def time_zone(self) -> str | None:
        """The house's time zone (IANA name, "Europe/London"), or None."""
        return None

    async def calendar_events(self, entity_id: str, start: float, end: float) -> list[dict]:
        """A calendar's events between two Unix times, as Home Assistant's
        calendar.get_events returns them (start, end, summary, location)."""
        return []

    async def todo_items(self, entity_id: str) -> list[dict]:
        """A to-do list's items, as Home Assistant's todo.get_items returns
        them (uid, summary, status, due, description)."""
        return []

    async def fire_event(self, event: str, data: dict) -> None:
        """Tell the house something happened (Home Assistant: an event that
        automations can trigger on, e.g. had_message_ack)."""

    # For subclasses: record a state and tell listeners if it changed.
    def _set(self, entity_id: str, state: str, attributes: dict) -> None:
        old = self._states.get(entity_id)
        if old and old.state == state and old.attributes == attributes:
            return
        new = EntityState(entity_id, state, dict(attributes))
        self._states[entity_id] = new
        for listener in self._listeners:
            try:
                listener(new)
            except Exception:
                log.exception("state listener failed")
