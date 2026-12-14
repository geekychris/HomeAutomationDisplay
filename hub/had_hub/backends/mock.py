"""A pretend house, for building and testing without Home Assistant.

It has at least one entity of every tile kind: lights, a fan, covers, a
lock, switches, an automation, a scene and a script, sensors of several
sorts, a person, the weather (with a forecast), a speaker and a heater.
Sensors have a history for graph tiles: what was recorded since the mock
started, and a made-up past before that.

The entities look exactly as Home Assistant reports them (same domains,
attributes and services), so whatever works against the mock works against
the real thing. Sensors drift, and the heater warms the living room when
it runs and the room cools towards the outdoor temperature when it does not.
"""
from __future__ import annotations

import asyncio
import copy
import logging
import math
import random
import time
from collections import deque
from datetime import datetime, timedelta, timezone

from .base import Backend

log = logging.getLogger(__name__)

DIMMABLE = {"supported_color_modes": ["brightness"], "color_mode": "brightness"}
ONOFF = {"supported_color_modes": ["onoff"], "color_mode": "onoff"}

HOUSE = {
    "light.living_room": ("on", {"friendly_name": "Living room", "brightness": 180, **DIMMABLE}),
    "light.kitchen": ("off", {"friendly_name": "Kitchen", **DIMMABLE}),
    "light.bedroom": ("off", {"friendly_name": "Bedroom", **DIMMABLE}),
    "light.porch": ("off", {"friendly_name": "Porch", **ONOFF}),
    "switch.coffee_maker": ("off", {"friendly_name": "Coffee maker"}),
    "switch.garden_pump": ("off", {"friendly_name": "Garden pump"}),
    "input_boolean.guest_mode": ("off", {"friendly_name": "Guest mode"}),
    "sensor.living_room_temperature": ("19.4", {
        "friendly_name": "Living room temp", "device_class": "temperature",
        "unit_of_measurement": "°C", "state_class": "measurement"}),
    "sensor.living_room_humidity": ("46", {
        "friendly_name": "Living room humidity", "device_class": "humidity",
        "unit_of_measurement": "%", "state_class": "measurement"}),
    "sensor.living_room_co2": ("780", {
        "friendly_name": "Living room CO2", "device_class": "carbon_dioxide",
        "unit_of_measurement": "ppm", "state_class": "measurement"}),
    "sensor.living_room_voc": ("140", {
        "friendly_name": "Living room VOC", "device_class": "volatile_organic_compounds_parts",
        "unit_of_measurement": "ppb", "state_class": "measurement"}),
    "sensor.outdoor_temperature": ("8.2", {
        "friendly_name": "Outside", "device_class": "temperature",
        "unit_of_measurement": "°C", "state_class": "measurement"}),
    "binary_sensor.front_door": ("off", {"friendly_name": "Front door", "device_class": "door"}),
    "fan.bedroom": ("off", {"friendly_name": "Bedroom fan", "supported_features": 1, "percentage": 0}),
    "cover.living_room_blind": ("open", {
        "friendly_name": "Living room blind", "device_class": "blind",
        "supported_features": 15, "current_position": 60}),
    "cover.garage_door": ("closed", {"friendly_name": "Garage door", "device_class": "garage", "supported_features": 3}),
    "lock.front_door": ("locked", {"friendly_name": "Front door lock", "supported_features": 0}),
    "automation.porch_light_at_dusk": ("on", {"friendly_name": "Porch light at dusk"}),
    "scene.movie_night": ("2026-01-01T18:00:00+00:00", {"friendly_name": "Movie night"}),
    "script.good_night": ("off", {"friendly_name": "Good night"}),
    "binary_sensor.kitchen_smoke": ("off", {"friendly_name": "Kitchen smoke", "device_class": "smoke"}),
    "sensor.door_lock_battery": ("64", {
        "friendly_name": "Lock battery", "device_class": "battery", "unit_of_measurement": "%"}),
    "person.alex": ("home", {"friendly_name": "Alex"}),
    "weather.home": ("partlycloudy", {"friendly_name": "Weather", "temperature": 8.2, "temperature_unit": "°C",
                                      "humidity": 71, "wind_speed": 14, "wind_speed_unit": "km/h"}),
    "media_player.living_room_speaker": ("paused", {
        "friendly_name": "Living room speaker", "media_title": "Blue in Green", "media_artist": "Miles Davis",
        "volume_level": 0.35, "is_volume_muted": False, "supported_features": 152461}),
    # A smart plug, as HA shows one: the switch, and readings beside it.
    "sensor.coffee_maker_power": ("0.0", {
        "friendly_name": "Coffee maker Power", "device_class": "power",
        "unit_of_measurement": "W", "state_class": "measurement"}),
    "sensor.coffee_maker_energy": ("12.84", {
        "friendly_name": "Coffee maker Energy", "device_class": "energy",
        "unit_of_measurement": "kWh", "state_class": "total_increasing"}),
    "sensor.coffee_maker_signal": ("-61", {
        "friendly_name": "Coffee maker Signal strength", "device_class": "signal_strength",
        "unit_of_measurement": "dBm"}),
    "climate.house_heater": ("heat", {
        "friendly_name": "Heating", "hvac_modes": ["off", "heat"], "hvac_action": "idle",
        "current_temperature": 19.4, "temperature": 20.5, "min_temp": 7, "max_temp": 30,
        "target_temp_step": 0.5, "temperature_unit": "°C", "supported_features": 1}),
}

# What HA's registries would add (backends/homeassistant.py): the device each
# entity belongs to, its area, and the entity category.
# device id -> (device name, area, [entity ids])
DEVICES = {
    "living_room_bulb": ("Living room bulb", "Living room", ["light.living_room"]),
    "kitchen_bulb": ("Kitchen bulb", "Kitchen", ["light.kitchen"]),
    "bedroom_bulb": ("Bedroom bulb", "Bedroom", ["light.bedroom"]),
    "porch_light": ("Porch light", "Outside", ["light.porch"]),
    "coffee_plug": ("Coffee maker", "Kitchen", ["switch.coffee_maker", "sensor.coffee_maker_power",
                                                 "sensor.coffee_maker_energy", "sensor.coffee_maker_signal"]),
    "garden_pump": ("Garden pump", "Outside", ["switch.garden_pump"]),
    "air_monitor": ("Air quality monitor", "Living room", ["sensor.living_room_temperature", "sensor.living_room_humidity",
                                                   "sensor.living_room_co2", "sensor.living_room_voc"]),
    "weather_station": ("Weather station", "Outside", ["sensor.outdoor_temperature"]),
    "front_door_contact": ("Front door contact", "Hall", ["binary_sensor.front_door"]),
    "front_door_lock": ("Front door lock", "Hall", ["lock.front_door", "sensor.door_lock_battery"]),
    "bedroom_fan": ("Bedroom fan", "Bedroom", ["fan.bedroom"]),
    "living_room_blind": ("Living room blind", "Living room", ["cover.living_room_blind"]),
    "garage_door": ("Garage door", "Garage", ["cover.garage_door"]),
    "kitchen_smoke": ("Kitchen smoke alarm", "Kitchen", ["binary_sensor.kitchen_smoke"]),
    "thermostat": ("Thermostat", "Living room", ["climate.house_heater"]),
    "speaker": ("Living room speaker", "Living room", ["media_player.living_room_speaker"]),
}
CATEGORY = {"sensor.coffee_maker_signal": "diagnostic", "sensor.door_lock_battery": "diagnostic"}


def registry_extras() -> dict[str, dict]:
    extra: dict[str, dict] = {}
    for device_id, (name, area, entity_ids) in DEVICES.items():
        for entity_id in entity_ids:
            extra[entity_id] = {"device": name, "device_id": device_id, "area": area}
    for entity_id, category in CATEGORY.items():
        extra.setdefault(entity_id, {})["entity_category"] = category
    return extra


# The speaker's playlist: next and previous go round it.
PLAYLIST = [("Blue in Green", "Miles Davis"), ("Avril 14th", "Aphex Twin"), ("Teardrop", "Massive Attack"),
            ("Pink Moon", "Nick Drake"), ("Windowlicker", "Aphex Twin")]
# How far a made-up history wanders from the value at start, by device class.
SWING = {"temperature": 1.5, "humidity": 6, "carbon_dioxide": 300, "volatile_organic_compounds_parts": 90,
         "power": 400, "battery": 2}
FORECAST_CONDITIONS = ["sunny", "partlycloudy", "cloudy", "rainy", "partlycloudy", "pouring", "sunny"]

# The mock family calendar's day: (hour, minute, minutes, title, location).
MOCK_DAY = [(7, 30, 30, "School run", ""), (9, 0, 60, "Stand-up", "Kitchen table"),
            (11, 0, 90, "Recording: podcast", "Studio"), (13, 0, 45, "Lunch with Sam", "Cafe"),
            (15, 30, 60, "Piano lesson", ""), (18, 30, 60, "Dinner", ""), (20, 0, 120, "Film night", "Living room")]

HEATER = "climate.house_heater"
ROOM_TEMP = "sensor.living_room_temperature"
OUTSIDE = "sensor.outdoor_temperature"


class MockBackend(Backend):
    name = "mock"

    def __init__(self, tick: float = 3.0, seed: int | None = None) -> None:
        super().__init__()
        self._tick = tick
        self._rand = random.Random(seed)
        self._task: asyncio.Task | None = None
        self._started = time.time()
        self._recorded: dict[str, deque] = {}       # entity -> (time, value) since start
        extras = registry_extras()
        for entity_id, (state, attrs) in copy.deepcopy(HOUSE).items():
            self._set(entity_id, state, {**attrs, **extras.get(entity_id, {})})
        self._set("calendar.family", "off", {"friendly_name": "Family"})
        today = datetime.now().astimezone().date()
        self._todo = {"todo.chores": [
            {"uid": "c1", "summary": "Empty the dishwasher", "status": "needs_action", "due": (today - timedelta(days=1)).isoformat()},
            {"uid": "c2", "summary": "Maths worksheet p. 12", "status": "needs_action", "due": today.isoformat()},
            {"uid": "c3", "summary": "Feed the cat", "status": "needs_action",
             "due": datetime.combine(today, datetime.min.time()).astimezone().replace(hour=18).isoformat()},
            {"uid": "c4", "summary": "Read chapter 4", "status": "needs_action", "due": (today + timedelta(days=2)).isoformat()},
            {"uid": "c5", "summary": "Tidy your room", "status": "needs_action"},
            {"uid": "c6", "summary": "Spelling list", "status": "completed"},
        ]}
        self._set("todo.chores", "5", {"friendly_name": "Chores"})

    async def start(self) -> None:
        if self._tick > 0:
            self._task = asyncio.create_task(self._run())

    async def stop(self) -> None:
        if self._task:
            self._task.cancel()

    # ------------------------------------------------------------ services

    async def todo_items(self, entity_id: str) -> list[dict]:
        return copy.deepcopy(self._todo.get(entity_id, []))

    async def call_service(self, domain: str, service: str, data: dict) -> None:
        entity_id = data.get("entity_id")
        if domain == "todo" and service == "update_item" and entity_id in self._todo:
            items = self._todo[entity_id]
            it = next((x for x in items if data.get("item") in (x["uid"], x["summary"])), None)
            if not it:
                raise ValueError(f"no item {data.get('item')} in {entity_id}")
            it["status"] = data.get("status", it["status"])
            log.info("mock: %s %s -> %s", entity_id, it["summary"], it["status"])
            self._set(entity_id, str(sum(x["status"] == "needs_action" for x in items)), dict(self.get(entity_id).attributes))
            return
        e = self.get(entity_id)
        if not e or e.domain != domain:
            raise ValueError(f"no entity {entity_id} in domain {domain}")
        log.info("service %s.%s %s", domain, service, data)
        attrs = dict(e.attributes)
        state = e.state
        if service == "toggle" and domain != "cover":
            service = "turn_off" if state == "on" else "turn_on"
        if domain == "fan" and service == "set_percentage":
            state, service = "on", "turn_on"
            attrs["percentage"] = int(data["percentage"])
        if domain == "cover":
            pos = {"open_cover": 100, "close_cover": 0,
                   "toggle": 0 if state in ("open", "opening") else 100}.get(service)
            if service == "set_cover_position":
                pos = int(data["position"])
            if pos is None:
                raise ValueError(f"cover has no service {service}")
            state = "open" if pos > 0 else "closed"
            if "current_position" in attrs:
                attrs["current_position"] = pos
        elif domain == "lock":
            if service not in ("lock", "unlock"):
                raise ValueError(f"lock has no service {service}")
            state = service + "ed"
        elif domain in ("scene", "script", "button", "input_button"):
            if service not in ("turn_on", "press"):
                raise ValueError(f"{domain} has no service {service}")
            log.info("mock: ran %s", entity_id)
            if domain != "script":
                return
            # A script runs for a moment, then stops.
            self._set(entity_id, "on", attrs)
            asyncio.get_running_loop().call_later(2, lambda: self._set(entity_id, "off", attrs))
            return
        elif domain in ("light", "switch", "input_boolean", "fan", "automation"):
            if service == "turn_off":
                state = "off"
                attrs.pop("brightness", None)
                if domain == "fan":
                    attrs["percentage"] = 0
            elif service == "turn_on":
                state = "on"
                if domain == "fan" and not attrs.get("percentage"):
                    attrs["percentage"] = 100
                if domain == "light" and "brightness" in attrs.get("supported_color_modes", []):
                    if "brightness_pct" in data:
                        attrs["brightness"] = round(data["brightness_pct"] * 255 / 100)
                    elif "brightness" in data:
                        attrs["brightness"] = int(data["brightness"])
                    else:
                        attrs.setdefault("brightness", 255)
            else:
                raise ValueError(f"{domain} has no service {service}")
        elif domain == "media_player":
            title = attrs.get("media_title")
            i = next((n for n, (t, _) in enumerate(PLAYLIST) if t == title), 0)
            if service == "media_play_pause":
                state = "paused" if state == "playing" else "playing"
            elif service in ("media_next_track", "media_previous_track"):
                i = (i + (1 if service == "media_next_track" else -1)) % len(PLAYLIST)
                attrs["media_title"], attrs["media_artist"] = PLAYLIST[i]
            elif service == "volume_set":
                attrs["volume_level"] = round(float(data["volume_level"]), 2)
            elif service in ("turn_on", "turn_off"):
                state = "idle" if service == "turn_on" else "off"
            else:
                raise ValueError(f"media_player has no service {service}")
        elif domain == "climate":
            if service == "set_temperature":
                attrs["temperature"] = float(data["temperature"])
            elif service == "set_hvac_mode":
                if data["hvac_mode"] not in attrs["hvac_modes"]:
                    raise ValueError(f"unsupported mode {data['hvac_mode']}")
                state = data["hvac_mode"]
            else:
                raise ValueError(f"climate has no service {service}")
            attrs["hvac_action"] = self._heater_action(state, attrs)
        else:
            raise ValueError(f"cannot call {domain}.{service}")
        self._set(entity_id, state, attrs)

    # ------------------------------------------------------------ graphs and forecasts

    def _set(self, entity_id: str, state: str, attributes: dict) -> None:
        super()._set(entity_id, state, attributes)
        try:
            v = float(state)
        except ValueError:
            return
        self._recorded.setdefault(entity_id, deque(maxlen=20000)).append((time.time(), v))

    async def history(self, entity_id: str, start: float, end: float) -> list[tuple[float, float]]:
        """What was recorded since the mock started, and before that a made-up
        past: a daily swing around the first value, with some noise, the
        same every time it is asked for."""
        rec = list(self._recorded.get(entity_id, ()))
        if not rec:
            return []
        out = [(t, v) for t, v in rec if start <= t <= end]
        before = [(t, v) for t, v in rec if t < start]
        if before:
            return [before[-1]] + out
        e = self.get(entity_id)
        swing = SWING.get(e.attributes.get("device_class") if e else None, abs(rec[0][1]) * 0.05 + 1)
        base = rec[0][1]
        rnd = random.Random(entity_id)
        phase = rnd.uniform(0, 2 * math.pi)
        made, t = [], start
        step = max(60.0, (end - start) / 400)
        while t < min(self._started, end):
            day = math.sin(2 * math.pi * t / 86400 + phase)
            wobble = math.sin(2 * math.pi * t / 5400 + phase * 3) * 0.25
            made.append((t, base + swing * (day + wobble) / 1.25 * 0.8 + rnd.uniform(-0.05, 0.05) * swing))
            t += step
        # Join the made-up past to the first real value without a jump.
        if made:
            gap = base - made[-1][1]
            n = min(len(made), 20)
            for k in range(n):
                tt, vv = made[len(made) - n + k]
                made[len(made) - n + k] = (tt, vv + gap * (k + 1) / n)
        return made + out

    async def calendar_events(self, entity_id: str, start: float, end: float) -> list[dict]:
        """calendar.family: the same made-up day, every day."""
        if entity_id != "calendar.family":
            return []
        out = []
        day = datetime.fromtimestamp(start).astimezone().replace(hour=0, minute=0, second=0, microsecond=0)
        while day.timestamp() < end:
            for h, m, mins, title, loc in MOCK_DAY:
                s = day + timedelta(hours=h, minutes=m)
                out.append({"start": s.isoformat(), "end": (s + timedelta(minutes=mins)).isoformat(),
                            "summary": title, "location": loc})
            out.append({"start": day.date().isoformat(), "end": (day + timedelta(days=1)).date().isoformat(),
                        "summary": "Bin day" if day.weekday() == 1 else "Gym class" if day.weekday() == 3 else "Dog walker"})
            day += timedelta(days=1)
        return out

    async def forecast(self, entity_id: str) -> list[dict]:
        e = self.get(entity_id)
        if not e or e.domain != "weather":
            return []
        now = float(e.attributes.get("temperature") or 10)
        today = datetime.now(timezone.utc).replace(hour=12, minute=0, second=0, microsecond=0)
        rnd = random.Random(today.date().isoformat())
        out = []
        for d in range(5):
            hi = now + 3 + rnd.uniform(-3, 3)
            out.append({"datetime": (today + timedelta(days=d)).isoformat(),
                        "condition": FORECAST_CONDITIONS[(today.toordinal() + d) % len(FORECAST_CONDITIONS)],
                        "temperature": round(hi, 1), "templow": round(hi - 4 - rnd.uniform(0, 4), 1)})
        return out

    def set_state(self, entity_id: str, state: str, **attrs) -> None:
        """Change an entity directly, as if something outside the hub did it
        (a wall switch, a sensor reading). For tests and the admin page."""
        e = self.get(entity_id)
        self._set(entity_id, state, {**(e.attributes if e else {}), **attrs})

    # ------------------------------------------------------------ simulation

    @staticmethod
    def _heater_action(mode: str, attrs: dict) -> str:
        if mode == "off":
            return "off"
        cur, tgt = attrs.get("current_temperature"), attrs.get("temperature")
        if cur is None or tgt is None:
            return "idle"
        # Hysteresis, like a real thermostat: on below target - 0.3, off at target.
        if attrs.get("hvac_action") == "heating":
            return "heating" if cur < tgt else "idle"
        return "heating" if cur < tgt - 0.3 else "idle"

    def _drift(self, entity_id: str, step: float, lo: float, hi: float, digits: int) -> None:
        e = self.get(entity_id)
        v = float(e.state) + self._rand.uniform(-step, step)
        v = max(lo, min(hi, v))
        self._set(entity_id, f"{v:.{digits}f}" if digits else str(int(round(v))), e.attributes)

    def step(self) -> None:
        """One tick of the simulated house."""
        heater = self.get(HEATER)
        outside = float(self.get(OUTSIDE).state)
        room = float(self.get(ROOM_TEMP).state)
        if heater.attributes.get("hvac_action") == "heating":
            room += 0.15
        else:
            room += (outside - room) * 0.01
        room += self._rand.uniform(-0.03, 0.03)
        self._set(ROOM_TEMP, f"{room:.1f}", self.get(ROOM_TEMP).attributes)
        attrs = dict(heater.attributes, current_temperature=round(room, 1))
        attrs["hvac_action"] = self._heater_action(heater.state, attrs)
        self._set(HEATER, heater.state, attrs)

        self._drift(OUTSIDE, 0.1, -5, 25, 1)
        self._drift("sensor.living_room_humidity", 1, 30, 70, 0)
        # CO2 creeps up while people are in, as it does in a closed room.
        co2 = self.get("sensor.living_room_co2")
        v = float(co2.state) + self._rand.uniform(-25, 35)
        if v > 1700:
            v = 650           # someone opened a window
        self._set("sensor.living_room_co2", str(int(max(400, v))), co2.attributes)
        self._drift("sensor.living_room_voc", 25, 20, 900, 0)

    async def _run(self) -> None:
        while True:
            await asyncio.sleep(self._tick)
            try:
                self.step()
            except Exception:
                log.exception("mock simulation step failed")
