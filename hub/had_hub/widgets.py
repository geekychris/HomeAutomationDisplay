"""The data behind the richer tiles: a sensor's history for graph tiles,
and the forecast for weather tiles.

Neither is part of an entity's state, so they travel in messages of their
own (docs/protocol.md): `hist` (a graph's points) and `fc` (the forecast).
The backends fetch the raw data (Home Assistant's recorder and its
weather.get_forecasts service; the mock makes it up), and this module
shapes it into what a display can hold.
"""
from __future__ import annotations

import math
from datetime import datetime

MAX_HIST_POINTS = 96        # what the firmware holds per graph
MAX_FORECAST = 5            # days
HOURS_CHOICES = (1, 3, 6, 12, 24, 48, 72, 168)
DEFAULT_HOURS = 24
VIEWS = ("graph", "gauge")  # ways to show a sensor besides the plain tile

# Gauge ranges by device class when the tile does not set its own.
GAUGE_RANGE = {
    "carbon_dioxide": (400, 2000), "volatile_organic_compounds_parts": (0, 1000),
    "volatile_organic_compounds": (0, 1500), "pm25": (0, 100), "pm10": (0, 200), "aqi": (0, 300),
    "humidity": (0, 100), "moisture": (0, 100), "battery": (0, 100), "temperature": (10, 30),
    "carbon_monoxide": (0, 50), "power": (0, 3000), "illuminance": (0, 1000), "pressure": (950, 1050),
}

DAY_NAMES = ("Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun")


def points_for(width: int | None) -> int:
    """How many points a graph gets: more on the big screens."""
    return MAX_HIST_POINTS if (width or 0) >= 800 else 48


def resample(samples: list[tuple[float, float]], start: float, end: float, n: int) -> list[float | None]:
    """Turn (time, value) samples into `n` evenly spaced points from `start`
    to `end`: each point is the time-weighted mean of the bucket, so a
    sensor that reports every second and one that reports once an hour both
    come out as a smooth line. A state holds until the next one. Buckets
    before the first sample are None."""
    if n <= 0 or end <= start:
        return []
    samples = sorted((t, v) for t, v in samples if v is not None and math.isfinite(v))
    width = (end - start) / n
    out: list[float | None] = []
    i = 0
    current: float | None = None
    # The value in force at `start`: the last sample at or before it.
    while i < len(samples) and samples[i][0] <= start:
        current = samples[i][1]
        i += 1
    for b in range(n):
        b0, b1 = start + b * width, start + (b + 1) * width
        t, total, covered = b0, 0.0, 0.0
        while i < len(samples) and samples[i][0] < b1:
            st, sv = samples[i]
            if current is not None:
                total += current * (st - t)
                covered += st - t
            t, current = st, sv
            i += 1
        if current is not None:
            total += current * (b1 - t)
            covered += b1 - t
        out.append(total / covered if covered > 0 else None)
    return out


def hist_msg(entity_id: str, hours: int, points: list[float | None], precision: int = 1) -> dict:
    """A graph's points for a display, rounded so the message stays small."""
    vals = [None if p is None else round(p, precision) for p in points]
    real = [v for v in vals if v is not None]
    m = {"t": "hist", "e": entity_id, "h": hours, "v": vals}
    if real:
        m["lo"], m["hi"] = min(real), max(real)
    return m


def _day(iso: str) -> str:
    try:
        return DAY_NAMES[datetime.fromisoformat(iso.replace("Z", "+00:00")).astimezone().weekday()]
    except (ValueError, TypeError):
        return ""


def _num(v):
    try:
        return round(float(v))
    except (TypeError, ValueError):
        return None


def forecast_msg(entity_id: str, forecast: list[dict]) -> dict:
    """HA's daily forecast (as weather.get_forecasts returns it) for a
    display: up to five days of day name, condition, high and low."""
    days = []
    for f in forecast[:MAX_FORECAST]:
        if not isinstance(f, dict):
            continue
        days.append({"d": _day(f.get("datetime", "")), "c": str(f.get("condition") or ""),
                     "hi": _num(f.get("temperature")), "lo": _num(f.get("templow"))})
    return {"t": "fc", "e": entity_id, "d": days}


def gauge_range(device_class: str | None, cfg: dict) -> tuple[float, float]:
    lo, hi = GAUGE_RANGE.get(device_class or "", (0, 100))
    lo = cfg.get("min", lo)
    hi = cfg.get("max", hi)
    return (lo, hi) if hi > lo else (lo, lo + 1)
