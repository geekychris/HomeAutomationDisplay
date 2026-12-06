"""Graph, gauge, weather and media tiles: the shaping, the layout, and what
a display is sent."""
import json
import unittest

from aiohttp.test_utils import TestClient, TestServer

from had_hub import entities as E
from had_hub import widgets as W
from had_hub.backends.mock import MockBackend
from had_hub.registry import ConfigError, Registry, validate_layout
from had_hub.server import Hub, make_app


class ShapingTests(unittest.TestCase):
    def test_resample_is_time_weighted_and_holds_values(self):
        # 10 until t=5, then 20: the bucket 0-10 averages 15.
        self.assertEqual(W.resample([(0, 10), (5, 20)], 0, 20, 2), [15.0, 20.0])
        # Nothing known before the first sample: a gap.
        self.assertEqual(W.resample([(10, 4)], 0, 20, 2), [None, 4.0])
        # A state from before the window carries in.
        self.assertEqual(W.resample([(-100, 7)], 0, 30, 3), [7.0, 7.0, 7.0])
        self.assertEqual(W.resample([], 0, 10, 4), [None] * 4)

    def test_hist_and_forecast_messages(self):
        m = W.hist_msg("sensor.t", 24, [None, 19.04, 21.26], 1)
        self.assertEqual((m["v"], m["lo"], m["hi"]), ([None, 19.0, 21.3], 19.0, 21.3))
        fc = W.forecast_msg("weather.home", [{"datetime": "2026-12-07T12:00:00+00:00", "condition": "rainy",
                                               "temperature": 9.6, "templow": 3.2}] * 7)
        self.assertEqual(len(fc["d"]), 5)
        self.assertEqual(fc["d"][0], {"d": "Mon", "c": "rainy", "hi": 10, "lo": 3})


class TileTests(unittest.TestCase):
    def setUp(self):
        self.b = MockBackend(tick=0, seed=1)

    def tile(self, eid, cfg, proto=2):
        return E.tile_def(eid, self.b.get(eid), cfg, proto)

    def test_views(self):
        g = self.tile("sensor.living_room_co2", {"view": "graph", "hours": 6})
        self.assertEqual((g["k"], g["h"], g["w"]), ("graph", 6, 2))
        ga = self.tile("sensor.living_room_co2", {"view": "gauge"})
        self.assertEqual((ga["k"], ga["lo"], ga["hi"], ga["wn"], ga["bd"]), ("gauge", 400, 2000, 1000, 1500))
        self.assertNotIn("w", ga)
        self.assertEqual(self.tile("sensor.living_room_humidity", {"view": "gauge", "min": 20, "max": 80})["lo"], 20)
        # A view that does not fit the entity is ignored.
        self.assertEqual(self.tile("light.kitchen", {"view": "graph"})["k"], "light")

    def test_old_firmware_gets_kinds_it_knows(self):
        for eid, cfg in (("sensor.living_room_co2", {"view": "graph"}), ("weather.home", {}),
                         ("media_player.living_room_speaker", {})):
            t = self.tile(eid, cfg, proto=1)
            self.assertEqual(t["k"], "sensor")
            self.assertNotIn("w", t)
        m = E.state_msg("media_player.living_room_speaker", self.b.get("media_player.living_room_speaker"))
        self.assertEqual((m["val"], m["ti"], m["ar"], m["vol"]), ("Paused", "Blue in Green", "Miles Davis", 35))

    def test_weather_state(self):
        m = E.state_msg("weather.home", self.b.get("weather.home"))
        self.assertEqual((m["val"], m["txt"], m["cond"], m["hum"], m["wind"]),
                         ("8.2", "Partly cloudy", "partlycloudy", 71, "14 km/h"))

    def test_validation(self):
        ok = validate_layout({"pages": [{"tiles": [
            {"entity": "sensor.living_room_co2", "view": "graph", "hours": "48"},
            {"entity": "sensor.living_room_co2", "view": "gauge", "min": "400", "max": "2500"},
            {"entity": "light.kitchen", "wide": True}]}]})
        self.assertEqual(ok["pages"][0]["tiles"][0], {"entity": "sensor.living_room_co2", "view": "graph", "hours": 48})
        self.assertEqual(ok["pages"][0]["tiles"][2]["wide"], True)
        with self.assertRaises(ConfigError):
            validate_layout({"pages": [{"tiles": [{"entity": "weather.home"}] * 4},
                                       {"tiles": [{"entity": "sensor.co2", "view": "gauge"}] * 3}]})
        for bad in ({"entity": "light.kitchen", "view": "graph"},
                    {"entity": "sensor.x", "view": "pie"},
                    {"entity": "sensor.x", "view": "graph", "hours": 5},
                    {"entity": "sensor.x", "view": "gauge", "min": 10, "max": 5}):
            with self.assertRaises(ConfigError):
                validate_layout({"pages": [{"tiles": [bad]}]})


class MediaTests(unittest.IsolatedAsyncioTestCase):
    async def test_controls(self):
        b = MockBackend(tick=0, seed=1)
        hub = Hub(b, Registry(None))
        eid = "media_player.living_room_speaker"
        await hub.act(eid, "play")
        self.assertEqual(b.get(eid).state, "playing")
        await hub.act(eid, "next")
        self.assertEqual(b.get(eid).attributes["media_title"], "Avril 14th")
        await hub.act(eid, "vol", 60)
        self.assertEqual(b.get(eid).attributes["volume_level"], 0.6)
        self.assertEqual(E.action_to_service(eid, b.get(eid), "vol", 150)[2]["volume_level"], 1.0)
        with self.assertRaises(E.ActionError):
            E.action_to_service(eid, b.get(eid), "bri", 3)


class ProtocolTests(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.backend = MockBackend(tick=0, seed=1)
        self.hub = Hub(self.backend, Registry(None))
        self.client = TestClient(TestServer(make_app(self.hub)))
        await self.client.start_server()
        self.hub.registry.set_layout("p4-test", {"pages": [{"tiles": [
            {"entity": "sensor.living_room_temperature", "view": "graph", "hours": 24},
            "weather.home", "media_player.living_room_speaker"]}]})

    async def asyncTearDown(self):
        await self.client.close()

    async def recv_until(self, ws, t):
        for _ in range(30):
            m = json.loads((await ws.receive(timeout=2)).data)
            if m["t"] == t:
                return m
        self.fail(f"no {t}")

    async def test_graph_and_forecast_reach_a_big_display(self):
        ws = await self.client.ws_connect("/ws")
        await ws.send_json({"t": "hello", "id": "p4-test", "proto": 2, "w": 1024, "h": 600})
        layout = await self.recv_until(ws, "layout")
        self.assertEqual([t["k"] for t in layout["pages"][0]["tiles"]], ["graph", "weather", "media"])
        hist = await self.recv_until(ws, "hist")
        self.assertEqual((hist["e"], hist["h"], len(hist["v"])), ("sensor.living_room_temperature", 24, 96))
        self.assertTrue(all(v is not None for v in hist["v"]))      # the mock makes up a full day
        fc = await self.recv_until(ws, "fc")
        self.assertEqual(len(fc["d"]), 5)
        await ws.send_json({"t": "act", "e": "media_player.living_room_speaker", "a": "play"})
        for _ in range(10):
            m = await self.recv_until(ws, "state")
            if m["e"] == "media_player.living_room_speaker":
                break
        self.assertEqual(m["st"], "playing")

    async def test_old_display_gets_no_extras(self):
        ws = await self.client.ws_connect("/ws")
        await ws.send_json({"t": "hello", "id": "p4-test", "proto": 1, "w": 320, "h": 240})
        layout = await self.recv_until(ws, "layout")
        self.assertEqual({t["k"] for t in layout["pages"][0]["tiles"]}, {"sensor"})
        seen = []
        for _ in range(3):
            seen.append(json.loads((await ws.receive(timeout=1)).data)["t"])
        self.assertEqual(seen, ["state"] * 3)
        with self.assertRaises(Exception):
            await ws.receive(timeout=0.3)


if __name__ == "__main__":
    unittest.main()
