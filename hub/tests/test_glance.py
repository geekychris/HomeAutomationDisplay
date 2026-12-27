import json
import unittest

from aiohttp.test_utils import TestClient, TestServer

from had_hub import glance as G
from had_hub.backends.mock import MockBackend
from had_hub.entities import EntityState
from had_hub.feeds import Feeds, WithFeeds
from had_hub.registry import ConfigError, Registry, validate_settings
from had_hub.server import Hub, make_app


def house():
    s = {
        "sensor.living_temp": EntityState("sensor.living_temp", "68.46", {
            "device_class": "temperature", "unit_of_measurement": "°F", "area": "Living room",
            "friendly_name": "Living room temperature"}),
        "sensor.living_hum": EntityState("sensor.living_hum", "41", {
            "device_class": "humidity", "unit_of_measurement": "%", "area": "Living room"}),
        "light.living_lamp": EntityState("light.living_lamp", "on", {
            "area": "Living room", "friendly_name": "Living room lamp"}),
        "light.living_ceiling": EntityState("light.living_ceiling", "off", {"area": "Living room"}),
        "switch.garage_heater": EntityState("switch.garage_heater", "off", {"area": "Garage"}),
        "binary_sensor.garage_door": EntityState("binary_sensor.garage_door", "on", {
            "device_class": "garage_door", "area": "Garage"}),
        "lock.front": EntityState("lock.front", "unlocked", {"area": "Garage"}),
        "sensor.outside_temp": EntityState("sensor.outside_temp", "88", {
            "device_class": "temperature", "unit_of_measurement": "°F"}),
        "sensor.gone": EntityState("sensor.gone", "unavailable", {}),
        "media_player.tv": EntityState("media_player.tv", "playing", {"area": "Living room"}),
    }
    return s.get


TILES = [{"entity": e} for e in (
    "sensor.living_temp", "sensor.living_hum", "light.living_lamp", "light.living_ceiling",
    "switch.garage_heater", "binary_sensor.garage_door", "lock.front", "sensor.outside_temp",
    "sensor.gone", "media_player.tv", "tool.calculator", "light.living_lamp")]


class CardTests(unittest.TestCase):
    def test_by_room(self):
        cards = G.cards(TILES, house(), "room")
        self.assertEqual([c["h"] for c in cards], ["Living room", "Garage", "Other"])
        living = cards[0]
        self.assertEqual([r["n"] for r in living["r"]], ["Temperature", "sensor.living_hum"])
        self.assertEqual(living["r"][0]["v"], "68.5")
        self.assertEqual(living["r"][0]["u"], "°F")
        self.assertEqual(living["k"], [{"n": "Lamp", "o": 1}, {"n": "light.living_c", "o": 0}])
        self.assertEqual(living["ks"], "1 of 2 on")
        garage = cards[1]
        self.assertEqual(garage["ks"], "0 of 1 on, 1 unlocked")
        self.assertEqual(garage["r"][0]["v"], "Open")

    def test_tile_name_wins(self):
        cards = G.cards([{"entity": "sensor.outside_temp", "name": "Pool"}], house(), "room")
        self.assertEqual(cards[0]["r"][0]["n"], "Pool")

    def test_named_like_the_room(self):
        get = {"sensor.k": EntityState("sensor.k", "closed", {"area": "Kitchen", "friendly_name": "Kitchen"}),
               "sensor.t": EntityState("sensor.t", "70", {"area": "Kitchen", "device_class": "temperature",
                                                          "friendly_name": "Kitchen"})}.get
        rows = G.cards([{"entity": "sensor.k"}, {"entity": "sensor.t"}], get, "room")[0]["r"]
        self.assertEqual([(r["n"], r["v"]) for r in rows], [("Sensor", "Closed"), ("Temperature", "70.0")])

    def test_page_title(self):
        self.assertEqual(G._page_title(["Game Room", "Garage", "Bedroom", "Master Bedroom"]), "Game Room, Garage +2")
        self.assertEqual(G._page_title(["Kitchen"]), "Kitchen")

    def test_by_type(self):
        cards = G.cards(TILES, house(), "type")
        self.assertEqual([c["h"] for c in cards],
                         ["Temperature", "Humidity", "Doors & windows", "Lights", "Switches", "Locks"])
        self.assertEqual(len(cards[0]["r"]), 2)
        self.assertEqual(cards[3]["ks"], "1 of 2 on")
        self.assertEqual(cards[5]["ks"], "1 unlocked")

    def test_kind_of(self):
        self.assertEqual(G.kind_of(EntityState("binary_sensor.m", "off", {"device_class": "motion"})), "Motion")
        self.assertEqual(G.kind_of(EntityState("sensor.co2", "500", {"device_class": "carbon_dioxide"})),
                         "Air quality")
        self.assertEqual(G.kind_of(EntityState("sensor.power", "5", {"device_class": "power"})), "Sensors")


class LayoutTests(unittest.TestCase):
    def many(self, n_rooms, per_room):
        states, tiles = {}, []
        for r in range(n_rooms):
            for i in range(per_room):
                eid = f"sensor.r{r}_{i}"
                states[eid] = EntityState(eid, str(i), {"area": f"Room {r}", "unit_of_measurement": "W"})
                tiles.append({"entity": eid})
        return tiles, states.get

    def test_columns_follow_the_screen(self):
        tiles, get = self.many(4, 3)
        cards = G.cards(tiles, get)
        wide = G.layout(cards, 800, 480)
        small = G.layout(cards, 320, 240)
        self.assertTrue(all(len(p["col"]) <= 2 for p in wide))
        self.assertTrue(all(len(p["col"]) == 1 for p in small))
        self.assertLess(len(wide), len(small))
        self.assertEqual(sum(len(c) for p in wide for c in p["col"]), 4)
        self.assertIn("Room 0", wide[0]["n"])

    def test_tall_card_splits(self):
        tiles, get = self.many(1, 20)
        pages = G.layout(G.cards(tiles, get), 800, 480)
        parts = [c for p in pages for col in p["col"] for c in col]
        self.assertGreater(len(parts), 1)
        self.assertEqual(sum(len(c["r"]) for c in parts), 20)
        self.assertEqual(parts[1]["h"], "Room 0 (more)")
        for p in pages:
            for col in p["col"]:
                self.assertLessEqual(sum(G._units(c, 170) for c in col), G.COLUMN_UNITS + 0.01)

    def test_message_size_is_capped(self):
        tiles, get = self.many(12, 7)
        msg = G.message(tiles, get, {"on": True}, {"w": 320, "h": 240})
        self.assertLessEqual(len(json.dumps(msg, ensure_ascii=False).encode()), G.MAX_BYTES_SMALL)
        self.assertGreater(len(msg["pg"]), 0)

    def test_off(self):
        msg = G.message(TILES, house(), {}, {"w": 800, "h": 480})
        self.assertEqual(msg, {"t": "glance", "on": 0, "s": 10, "idle": 120, "pg": []})


class SettingsTests(unittest.TestCase):
    def test_validate(self):
        g = validate_settings({"glance": {"on": 1, "by": "type", "s": 1, "idle_min": "5"}})["glance"]
        self.assertEqual(g, {"on": True, "by": "type", "s": 3, "idle_min": 5})
        with self.assertRaises(ConfigError):
            validate_settings({"glance": {"by": "colour"}})
        r = Registry(None)
        self.assertEqual(r.settings("p4-x")["glance"], G.DEFAULTS)


class GlanceHubTests(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.house = MockBackend(tick=0, seed=1)
        self.house._set("sensor.den_temp", "70", {"device_class": "temperature", "unit_of_measurement": "°F",
                                                  "area": "Den"})
        self.house._set("light.den", "off", {"area": "Den"})
        self.hub = Hub(WithFeeds(self.house, Feeds({})), Registry(None))
        self.client = TestClient(TestServer(make_app(self.hub)))
        await self.client.start_server()
        r = await self.client.put("/api/displays/s3-den", json={"name": "Den", "pages": [
            {"name": "Den", "tiles": [{"entity": "sensor.den_temp"}, {"entity": "light.den"}]}]})
        self.assertEqual(r.status, 200)

    async def asyncTearDown(self):
        await self.client.close()

    async def connect(self, proto=10):
        ws = await self.client.ws_connect("/ws")
        await ws.send_json({"t": "hello", "id": "s3-den", "name": "x", "fw": "0.13.0", "proto": proto,
                            "w": 800, "h": 480})
        return ws

    async def until(self, ws, t, timeout=2):
        for _ in range(60):
            m = json.loads((await ws.receive(timeout=timeout)).data)
            if m["t"] == t:
                return m
        raise AssertionError(f"no {t}")

    async def test_settings_turn_it_on_and_changes_follow(self):
        ws = await self.connect()
        self.assertEqual((await self.until(ws, "glance"))["on"], 0)
        r = await self.client.put("/api/displays/s3-den/settings",
                                  json={"glance": {"on": True, "by": "room", "s": 8, "idle_min": 1}})
        self.assertEqual(r.status, 200)
        self.assertTrue((await r.json())["glance"]["on"])
        g = await self.until(ws, "glance")
        self.assertEqual((g["on"], g["s"], g["idle"]), (1, 8, 60))
        card = g["pg"][0]["col"][0][0]
        self.assertEqual((card["h"], card["ks"]), ("Den", "0 of 1 on"))
        self.house._set("light.den", "on", {"area": "Den"})
        g = await self.until(ws, "glance", timeout=G_WAIT)
        self.assertEqual(g["pg"][0]["col"][0][0]["ks"], "1 of 1 on")

    async def test_items_point_at_their_tiles(self):
        # The clock tile and a tile this display is not sent (no speaker) must not shift the count wrongly.
        r = await self.client.put("/api/displays/s3-den", json={"name": "Den", "pages": [
            {"name": "A", "tiles": [{"entity": "tool.speaker"}, {"entity": "tool.clock"}]},
            {"name": "B", "tiles": [{"entity": "sensor.den_temp"}, {"entity": "light.den"}]}]})
        self.assertEqual(r.status, 200)
        await self.client.put("/api/displays/s3-den/settings", json={"glance": {"on": True}})
        ws = await self.connect()
        flat = [t["e"] for p in (await self.until(ws, "layout"))["pages"] for t in p["tiles"]]
        card = (await self.until(ws, "glance"))["pg"][0]["col"][0][0]
        self.assertEqual(flat, ["tool.clock", "sensor.den_temp", "light.den"])
        self.assertEqual((flat[card["r"][0]["i"]], flat[card["k"][0]["i"]]), ("sensor.den_temp", "light.den"))

    async def test_display_sets_the_cadence(self):
        await self.client.put("/api/displays/s3-den/settings", json={"glance": {"on": True, "by": "type"}})
        ws = await self.connect()
        await self.until(ws, "glance")
        for secs in (30, 0):
            await ws.send_json({"t": "glance", "s": secs})
            self.assertEqual((await self.until(ws, "glance"))["s"], secs)
            g = self.hub.registry.settings("s3-den")["glance"]
            self.assertEqual((g["s"], g["by"], g["on"]), (secs, "type", True))
        await ws.send_json({"t": "glance", "s": "x"})
        await self.until(ws, "error")

    async def test_old_firmware_gets_none(self):
        await self.client.put("/api/displays/s3-den/settings", json={"glance": {"on": True}})
        ws = await self.connect(proto=9)
        await self.until(ws, "layout")
        with self.assertRaises(Exception):
            await self.until(ws, "glance", timeout=0.5)


G_WAIT = 4
