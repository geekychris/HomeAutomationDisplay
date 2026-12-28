import json
import tempfile
import unittest
from pathlib import Path

from aiohttp.test_utils import TestClient, TestServer

from had_hub import recent as R
from had_hub.backends.mock import MockBackend
from had_hub.feeds import Feeds, WithFeeds
from had_hub.registry import ConfigError, Registry, validate_settings
from had_hub.server import Hub, make_app

DAY = 24 * 3600
ALL = ["light.kitchen", "light.porch", "switch.coffee_maker", "switch.garden_pump"]


class SettingsTests(unittest.TestCase):
    def test_defaults_and_checks(self):
        self.assertEqual(R.settings(None), {"on": False, "at": 0, "n": 0, "name": "Recent"})
        self.assertEqual(R.settings({"on": 1, "at": "2", "n": 6, "name": "  Mine  "}),
                         {"on": True, "at": 2, "n": 6, "name": "Mine"})
        self.assertEqual(R.settings({"name": ""})["name"], "Recent")
        with self.assertRaises(ValueError):
            R.settings({"n": 5})
        with self.assertRaises(ConfigError):
            validate_settings({"recent": {"at": "x"}})
        self.assertEqual(R.page_size(0, True), 8)
        self.assertEqual(R.page_size(0, False), 4)
        self.assertEqual(R.page_size(6, False), 6)


class UsageTests(unittest.TestCase):
    def test_often_and_lately(self):
        u = R.Usage(None)
        t = 1_000_000.0
        for _ in range(4):
            u.record("d", "switch.coffee_maker", t - 21 * DAY)     # a lot, three weeks ago: 4/8
        for _ in range(2):
            u.record("d", "light.porch", t - DAY)                  # twice yesterday: ~1.8
        u.record("d", "light.kitchen", t)                          # once, now: 1
        self.assertEqual(u.ranked("d", ALL, t), ["light.porch", "light.kitchen", "switch.coffee_maker"])
        self.assertEqual(u.ranked("d", ["light.kitchen"], t), ["light.kitchen"])    # only what it has
        self.assertEqual(u.ranked("other", ALL, t), [])

    def test_the_page_waits_for_quiet_then_holds_its_order(self):
        u = R.Usage(None)
        t = 1_000_000.0
        u.record("d", "light.porch", t)
        self.assertFalse(u.update("d", ALL, 4, t + 10))                     # still in use
        self.assertTrue(u.update("d", ALL, 4, t + R.QUIET))                 # quiet: fills
        self.assertEqual(u.shown("d"), ["light.porch"])
        # Room for more: a new one joins at the next quiet moment.
        u.record("d", "light.kitchen", t + 200)
        u.record("d", "light.kitchen", t + 201)
        self.assertTrue(u.update("d", ALL, 4, t + 201 + R.QUIET))
        self.assertEqual(u.shown("d"), ["light.kitchen", "light.porch"])
        # A full page: only a new order, so it waits for REORDER.
        u2 = R.Usage(None)
        for e in ALL[:2]:
            u2.record("d", e, t)
        u2.update("d", ALL, 2, t + R.QUIET)
        first = u2.shown("d")
        for _ in range(3):
            u2.record("d", first[1], t + 500)
        self.assertFalse(u2.update("d", ALL, 2, t + 500 + R.QUIET))
        self.assertTrue(u2.update("d", ALL, 2, t + R.QUIET + R.REORDER + 1))
        self.assertEqual(u2.shown("d"), [first[1], first[0]])

    def test_a_tile_taken_off_the_display_goes_at_once(self):
        u = R.Usage(None)
        t = 1_000_000.0
        for e in ALL[:2]:
            u.record("d", e, t)
        u.update("d", ALL, 2, t + R.QUIET)
        self.assertTrue(u.update("d", ["light.kitchen"], 2, t + R.QUIET + 1))
        self.assertEqual(u.shown("d"), ["light.kitchen"])

    def test_saved_and_forgotten(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "recent.json"
            u = R.Usage(path)
            u.record("d", "light.porch", 1000.0)
            u.update("d", ALL, 4, 1000.0 + R.QUIET)
            u.save()
            again = R.Usage(path)
            self.assertEqual(again.shown("d"), ["light.porch"])
            again.forget("d")
            self.assertEqual((again.shown("d"), again.ranked("d", ALL)), ([], []))


class RecentHubTests(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.house = MockBackend(tick=0, seed=1)
        self.hub = Hub(WithFeeds(self.house, Feeds({})), Registry(None))
        self.client = TestClient(TestServer(make_app(self.hub)))
        await self.client.start_server()
        r = await self.client.put("/api/displays/s3-den", json={"name": "Den", "pages": [
            {"name": "Lights", "tiles": [{"entity": "light.kitchen"}, {"entity": "light.porch"}]},
            {"name": "Plugs", "tiles": [{"entity": "switch.coffee_maker"}, {"entity": "switch.garden_pump"},
                                        {"entity": "tool.clock"}]}]})
        self.assertEqual(r.status, 200)

    async def asyncTearDown(self):
        await self.client.close()

    async def connect(self, proto=11):
        ws = await self.client.ws_connect("/ws")
        await ws.send_json({"t": "hello", "id": "s3-den", "name": "x", "fw": "0.15.0", "proto": proto,
                            "w": 800, "h": 480})
        return ws

    async def until(self, ws, t, timeout=2):
        for _ in range(80):
            m = json.loads((await ws.receive(timeout=timeout)).data)
            if m["t"] == t:
                return m
        raise AssertionError(f"no {t}")

    async def test_off_by_default(self):
        ws = await self.connect()
        lay = await self.until(ws, "layout")
        self.assertEqual([p["n"] for p in lay["pages"]], ["Lights", "Plugs"])

    async def test_taps_fill_it_where_it_was_put(self):
        ws = await self.connect()
        await self.until(ws, "layout")
        r = await self.client.put("/api/displays/s3-den/settings",
                                  json={"recent": {"on": True, "at": 1, "name": "Mine"}})
        self.assertEqual((await r.json())["recent"]["at"], 1)
        lay = await self.until(ws, "layout")
        self.assertEqual([p["n"] for p in lay["pages"]], ["Lights", "Mine", "Plugs"])
        self.assertEqual((lay["pages"][1]["tiles"], lay["pages"][1]["rc"]), ([], 1))     # nothing used yet
        for _ in range(2):
            await ws.send_json({"t": "act", "e": "switch.garden_pump", "a": "toggle"})
        await ws.send_json({"t": "act", "e": "light.porch", "a": "toggle"})
        await self.until(ws, "state")
        self.hub.recent_tick()                       # just used: it waits
        r = await self.client.get("/api/displays")
        den = next(d for d in await r.json() if d["id"] == "s3-den")
        self.assertEqual(den["recent_shown"], [])
        self.hub.recent.d["s3-den"]["last"] -= R.QUIET
        self.hub.recent_tick()
        lay = await self.until(ws, "layout")
        self.assertEqual([t["e"] for t in lay["pages"][1]["tiles"]], ["switch.garden_pump", "light.porch"])
        # The glance screen still points at the tiles on their own pages.
        await self.client.put("/api/displays/s3-den/settings", json={"glance": {"on": True}})
        g = await self.until(ws, "glance")
        while not g["on"]:
            g = await self.until(ws, "glance")
        idx = [k["i"] for p in g["pg"] for col in p["col"] for card in col for k in card.get("k", [])]
        self.assertTrue(idx and all(i not in (2, 3) for i in idx), idx)
        # Start over.
        r = await self.client.post("/api/displays/s3-den/recent/forget")
        self.assertEqual(r.status, 200)
        lay = await self.until(ws, "layout")
        self.assertEqual(lay["pages"][1]["tiles"], [])

    async def test_last_and_older_firmware_with_six_pages(self):
        ws = await self.connect(proto=10)
        await self.until(ws, "layout")
        await self.client.put("/api/displays/s3-den/settings", json={"recent": {"on": True, "at": 99}})
        self.assertEqual([p["n"] for p in (await self.until(ws, "layout"))["pages"]], ["Lights", "Plugs", "Recent"])
        # Six pages already: firmware before 0.15.0 holds no seventh.
        six = [{"name": f"P{i}", "tiles": [{"entity": "light.kitchen"}]} for i in range(6)]
        await self.client.put("/api/displays/s3-den", json={"name": "Den", "pages": six})
        self.assertNotIn("Recent", [p["n"] for p in self.hub.layout_msg("s3-den", 10)["pages"]])
        self.assertIn("Recent", [p["n"] for p in self.hub.layout_msg("s3-den", 11)["pages"]])
