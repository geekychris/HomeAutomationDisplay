import json
import unittest

from aiohttp.test_utils import TestClient, TestServer

from had_hub.backends.mock import MockBackend
from had_hub.feeds import Feeds, WithFeeds
from had_hub.registry import Registry
from had_hub.server import Hub, make_app

WAV = b"RIFF\x24\x00\x00\x00WAVEfmt " + b"\x00" * 24


class SpeakingMock(MockBackend):
    """The mock house, with speech and a way to fire an alert event."""

    def __init__(self):
        super().__init__(tick=0, seed=1)
        self.said = []
        self._alerts = []

    def subscribe_alerts(self, listener):
        self._alerts.append(listener)

    def fire(self, data):
        for listener in self._alerts:
            listener(data)

    async def tts_wav(self, message, engine=None):
        self.said.append(message)
        return WAV


class AlertTests(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.house = SpeakingMock()
        self.hub = Hub(WithFeeds(self.house, Feeds({})), Registry(None),
                       radio=[{"name": "KEXP", "url": "https://example.com/kexp.aac"},
                              {"name": "Groove Salad", "url": "https://example.com/gs.mp3"}])
        self.client = TestClient(TestServer(make_app(self.hub)))
        await self.client.start_server()

    async def asyncTearDown(self):
        await self.client.close()

    async def connect(self, display_id, aud):
        ws = await self.client.ws_connect("/ws")
        await ws.send_json({"t": "hello", "id": display_id, "name": display_id, "fw": "0.8.0",
                            "proto": 3, "aud": aud})
        await self.until(ws, "layout")
        return ws

    async def until(self, ws, t):
        for _ in range(30):
            m = json.loads((await ws.receive(timeout=2)).data)
            if m["t"] == t:
                return m
        raise AssertionError(f"no {t}")

    async def test_speech_only_to_displays_with_a_speaker(self):
        big = await self.connect("p4-big", 1)
        small = await self.connect("cyd-small", 0)
        r = await self.client.post("/api/alert", json={"sound": "doorbell", "message": "Someone is at the door",
                                                       "volume": 60})
        self.assertEqual(r.status, 200)
        self.assertEqual(sorted((await r.json())["displays"]), ["cyd-small", "p4-big"])
        m = await self.until(big, "alert")
        self.assertEqual((m["snd"], m["ttl"], m["msg"], m["vol"]), ("doorbell", "Doorbell", "Someone is at the door", 60))
        wav = await self.client.get(m["path"])
        self.assertEqual(await wav.read(), WAV)
        s = await self.until(small, "alert")
        self.assertNotIn("path", s)                     # no speaker: the banner only
        self.assertEqual(self.house.said, ["Someone is at the door"])

    async def test_by_name_and_event(self):
        await self.client.put("/api/displays/p4-big", json={"name": "Living room", "pages": []})
        big = await self.connect("p4-big", 1)
        await self.connect("cyd-small", 0)
        self.house.fire({"display": "living ROOM", "sound": "chime", "message": "Dinner", "speak": False})
        m = await self.until(big, "alert")
        self.assertEqual((m["snd"], m["msg"]), ("chime", "Dinner"))
        self.assertNotIn("path", m)
        self.assertEqual(self.house.said, [])

    async def test_bad_sound(self):
        r = await self.client.post("/api/alert", json={"sound": "kazoo"})
        self.assertEqual(r.status, 400)

    async def test_audio_is_public(self):
        self.hub.admin_allowed = lambda ip: False
        self.assertEqual((await self.client.get("/audio/nope.wav")).status, 404)    # not 403
        self.assertEqual((await self.client.post("/api/alert", json={})).status, 403)

    async def test_calculator_tile(self):
        await self.client.put("/api/displays/p4-big", json={"name": "x", "pages": [{"name": "A", "tiles": ["tool.calculator"]}]})
        ws = await self.client.ws_connect("/ws")
        await ws.send_json({"t": "hello", "id": "p4-big", "name": "x", "fw": "0.8.0", "proto": 3})
        m = await self.until(ws, "layout")
        self.assertEqual(m["pages"][0]["tiles"][0], {"e": "tool.calculator", "k": "calc", "n": "Calculator", "ic": "calc"})


class RadioTests(AlertTests):
    async def test_radio_in_layout_only_with_a_speaker(self):
        await self.client.put("/api/displays/p4-big", json={"name": "x", "pages": [{"name": "A", "tiles": ["tool.speaker", "light.kitchen"]}]})
        await self.client.put("/api/displays/cyd-small", json={"name": "y", "pages": [{"name": "A", "tiles": ["tool.speaker", "light.kitchen"]}]})
        for display_id, aud in (("p4-big", 1), ("cyd-small", 0)):
            ws = await self.client.ws_connect("/ws")
            await ws.send_json({"t": "hello", "id": display_id, "name": "x", "fw": "0.8.0", "proto": 3, "aud": aud})
            m = await self.until(ws, "layout")
            kinds = [t["k"] for t in m["pages"][0]["tiles"]]
            if aud:
                self.assertEqual(kinds, ["speaker", "light"])
                self.assertEqual(m["radio"], [{"n": "KEXP", "p": "/stream/0.wav"}, {"n": "Groove Salad", "p": "/stream/1.wav"}])
            else:
                self.assertEqual(kinds, ["light"])
                self.assertNotIn("radio", m)

    async def test_sixteen_stations(self):
        stations = [{"name": f"S{i}", "url": f"https://example.com/{i}.mp3"} for i in range(20)]
        r = await self.client.put("/api/radio", json={"stations": stations})
        self.assertEqual(len((await r.json())["stations"]), 16)
        big = await self.connect("p4-big", 1)
        await self.client.put("/api/displays/p4-big", json={"name": "x", "pages": [{"name": "A", "tiles": ["tool.speaker"]}]})
        lay = await self.until(big, "layout")
        self.assertEqual(lay["radio"][15], {"n": "S15", "p": "/stream/15.wav"})

    async def test_play_and_stop(self):
        big = await self.connect("p4-big", 1)
        await self.connect("cyd-small", 0)
        r = await self.client.post("/api/play", json={"station": "groove salad", "volume": 40})
        self.assertEqual((await r.json())["displays"], ["p4-big"])          # only where there is a speaker
        m = await self.until(big, "play")
        self.assertEqual((m["p"], m["n"], m["vol"]), ("/stream/1.wav", "Groove Salad", 40))
        self.house.fire({"_event": "had_play", "url": "https://example.com/x.mp3", "name": "Mine"})
        m = await self.until(big, "play")
        self.assertTrue(m["p"].startswith("/stream/u"))
        self.house.fire({"_event": "had_stop"})
        await self.until(big, "stop")
        self.assertEqual((await self.client.post("/api/play", json={"station": "nope"})).status, 400)

    async def test_timer_and_time_zone(self):
        self.house.time_zone = lambda: "Europe/London"
        big = await self.connect("p4-big", 1)
        await self.client.put("/api/displays/p4-big", json={"name": "x", "pages": [{"name": "A", "tiles": ["tool.clock"]}]})
        m = await self.until(big, "layout")
        self.assertEqual(m["tz"], "GMT0BST,M3.5.0/1,M10.5.0")
        self.assertEqual(m["pages"][0]["tiles"][0]["k"], "clock")
        self.house.fire({"_event": "had_timer", "minutes": 2.5, "name": "Pasta"})
        t = await self.until(big, "timer")
        self.assertEqual((t["s"], t["n"]), (150, "Pasta"))
        self.assertEqual((await self.client.post("/api/timer", json={"minutes": 0})).status, 400)

    async def test_say_from_the_display(self):
        big = await self.connect("p4-big", 1)
        await big.send_json({"t": "say", "msg": "Testing"})
        m = await self.until(big, "alert")
        self.assertEqual((m["msg"], m["snd"]), ("Testing", ""))
        self.assertIn("path", m)


if __name__ == "__main__":
    unittest.main()
