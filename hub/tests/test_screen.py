import json
import unittest

from aiohttp.test_utils import TestClient, TestServer

from had_hub.backends.mock import MockBackend
from had_hub.feeds import Feeds, WithFeeds
from had_hub.registry import ConfigError, Registry, validate_settings
from had_hub.server import Hub, make_app


class SettingsTests(unittest.TestCase):
    def test_validate(self):
        s = validate_settings({"screen": {"bright": 150, "dim": "5", "idle_min": 2, "lux": "sensor.lux"},
                               "quiet": {"from": "22:00", "to": "07:00", "volume": 15}})
        self.assertEqual(s["screen"]["bright"], 100)
        self.assertEqual((s["screen"]["dim"], s["screen"]["idle_min"], s["screen"]["night"]), (5, 2, None))
        self.assertEqual(s["quiet"]["volume"], 15)
        with self.assertRaises(ConfigError):
            validate_settings({"quiet": {"from": "25:00", "to": "07:00"}})
        with self.assertRaises(ConfigError):
            validate_settings({"screen": {"lux": "not an entity"}})
        self.assertIsNone(validate_settings({"quiet": None})["quiet"])

    def test_radio_list(self):
        r = Registry(None)
        self.assertIsNone(r.radio())
        self.assertEqual(r.set_radio([{"name": "A", "url": "https://a"}]), [{"name": "A", "url": "https://a"}])
        with self.assertRaises(ConfigError):
            r.set_radio([{"name": "B", "url": "ftp://b"}])


class ScreenTests(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.house = MockBackend(tick=0, seed=1)
        self.hub = Hub(WithFeeds(self.house, Feeds({})), Registry(None),
                       radio=[{"name": "From options", "url": "https://o"}])
        self.client = TestClient(TestServer(make_app(self.hub)))
        await self.client.start_server()

    async def asyncTearDown(self):
        await self.client.close()

    async def connect(self, display_id="p4-big"):
        ws = await self.client.ws_connect("/ws")
        await ws.send_json({"t": "hello", "id": display_id, "name": "x", "fw": "0.8.0", "proto": 3, "aud": 1})
        return ws

    async def until(self, ws, t):
        for _ in range(40):
            m = json.loads((await ws.receive(timeout=2)).data)
            if m["t"] == t:
                return m
        raise AssertionError(f"no {t}")

    async def test_follows_a_light_sensor_and_wakes_on_motion(self):
        self.house._set("sensor.hall_lux", "0", {"device_class": "illuminance"})
        self.house._set("binary_sensor.hall_motion", "off", {"device_class": "motion"})
        r = await self.client.put("/api/displays/p4-big/settings", json={"screen": {
            "bright": 90, "dim": 5, "idle_min": 3, "night": 20, "lux": "sensor.hall_lux", "motion": "binary_sensor.hall_motion"}})
        self.assertEqual(r.status, 200)
        ws = await self.connect()
        layout = await self.until(ws, "layout")
        self.assertEqual(layout["scr"], {"b": 20, "dim": 5, "idle": 180})        # a dark room: the night level
        self.house._set("sensor.hall_lux", "300", {"device_class": "illuminance"})
        self.assertEqual((await self.until(ws, "scr"))["b"], 90)                 # bright room: full
        self.house._set("binary_sensor.hall_motion", "on", {"device_class": "motion"})
        await self.until(ws, "wake")

    async def test_night_by_the_sun(self):
        self.house._set("sun.sun", "above_horizon", {})
        await self.client.put("/api/displays/p4-big/settings", json={"screen": {"bright": 80, "night": 25}})
        ws = await self.connect()
        self.assertEqual((await self.until(ws, "layout"))["scr"]["b"], 80)
        self.house._set("sun.sun", "below_horizon", {})
        self.assertEqual((await self.until(ws, "scr"))["b"], 25)

    async def test_quiet_hours_cap_alerts(self):
        await self.client.put("/api/displays/p4-big/settings",
                              json={"quiet": {"from": "00:00", "to": "23:59", "volume": 10}})
        ws = await self.connect()
        await self.until(ws, "layout")
        await self.client.post("/api/alert", json={"sound": "chime", "volume": 90})
        self.assertEqual((await self.until(ws, "alert"))["vol"], 10)

    async def test_radio_edited_on_the_admin_page(self):
        self.assertEqual((await (await self.client.get("/api/radio")).json())["stations"][0]["name"], "From options")
        ws = await self.connect()
        await self.until(ws, "layout")
        r = await self.client.put("/api/radio", json={"stations": [{"name": "Mine", "url": "https://m"}]})
        self.assertEqual(r.status, 200)
        layout = await self.until(ws, "layout")                                 # pushed again with the new list
        self.assertEqual(layout["radio"], [{"n": "Mine", "p": "/stream/0.wav"}])
        self.assertEqual((await self.client.put("/api/radio", json={"stations": [{"url": "nope"}]})).status, 400)


if __name__ == "__main__":
    unittest.main()
