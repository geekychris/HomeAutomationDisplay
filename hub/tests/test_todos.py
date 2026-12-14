import datetime as dt
import json
import time
import unittest
from unittest import mock

from aiohttp.test_utils import TestClient, TestServer

from had_hub import todos as T
from had_hub.backends.mock import MockBackend
from had_hub.feeds import Feeds, WithFeeds
from had_hub.registry import ConfigError, Registry, validate_layout
from had_hub.server import Hub, make_app

UTC = dt.timezone.utc


class ItemTests(unittest.TestCase):
    def test_normalize_both_forms(self):
        a = T.normalize({"id": "b2f1", "title": "Maths", "due": "2026-12-14", "status": "open", "priority": 1}, UTC)
        self.assertEqual((a["st"], a["allday"], a["p"]), ("open", True, 1))
        h = T.normalize({"uid": "x", "summary": "Bins", "status": "completed",
                         "due": "2026-12-14T17:00:00+00:00", "description": "green one"}, UTC)
        self.assertEqual((h["st"], h["allday"], h["notes"]), ("done", False, "green one"))
        self.assertIsNone(T.normalize({"title": "no id"}, UTC))
        self.assertEqual(T.normalize({"id": "1", "title": "x", "status": "weird"}, UTC)["st"], "open")

    def test_order(self):
        tz = UTC
        items = [T.normalize(x, tz) for x in (
            {"id": "a", "title": "no date"},
            {"id": "b", "title": "later", "due": "2026-12-20"},
            {"id": "c", "title": "done", "status": "done"},
            {"id": "d", "title": "today 9", "due": "2026-12-14T09:00:00Z"},
            {"id": "e", "title": "today", "due": "2026-12-14"},
        )]
        self.assertEqual([x["id"] for x in T.order(items)], ["d", "e", "b", "a", "c"])

    def test_short_ids(self):
        self.assertEqual(T.short_id("b2f1"), "b2f1")
        self.assertEqual(len(T.short_id("x" * 80)), 16)
        self.assertEqual(len(T.short_id('has "quotes"')), 16)

    def test_tile_options(self):
        cfg = validate_layout({"pages": [{"name": "Sam", "tiles": [
            {"entity": "todo.had_sam_school", "also": ["todo.had_sam_chores"], "page": True, "done": False}]}]})
        t = cfg["pages"][0]["tiles"][0]
        self.assertEqual((t["also"], t["page"], t["done"]), (["todo.had_sam_chores"], True, False))
        with self.assertRaises(ConfigError):
            validate_layout({"pages": [{"name": "x", "tiles": [{"entity": "todo.a", "also": ["calendar.b"]}]}]})

    def test_ticks_hold_until_a_newer_rev(self):
        td = T.Todos(None)
        eid = td.push("sam_school", {"rev": 5, "items": [{"id": "a", "title": "Maths"}]})
        td.tick(eid, "a", "done")
        td.push("sam_school", {"rev": 5, "items": [{"id": "a", "title": "Maths"}]})      # an old list
        self.assertEqual(td._with_ticks(eid, td.pushed[eid]["items"])[0]["st"], "done")
        td.push("sam_school", {"rev": 6, "items": [{"id": "a", "title": "Maths", "status": "checking"}]})
        self.assertEqual(td._with_ticks(eid, td.pushed[eid]["items"])[0]["st"], "checking")
        td.tick(eid, "a", "open")
        with mock.patch("time.time", return_value=time.time() + T.TICK_HOLD + 1):
            self.assertEqual(td._with_ticks(eid, td.pushed[eid]["items"])[0]["st"], "checking")


class HubTests(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.house = MockBackend(tick=0, seed=1)
        self.hub = Hub(WithFeeds(self.house, Feeds({})), Registry(None))
        self.events = []

        async def fire(event, data):
            self.events.append((event, data))
        self.house.fire_event = fire
        self.client = TestClient(TestServer(make_app(self.hub)))
        await self.client.start_server()

    async def asyncTearDown(self):
        await self.client.close()

    async def connect(self, display_id, proto=8):
        ws = await self.client.ws_connect("/ws")
        await ws.send_json({"t": "hello", "id": display_id, "name": display_id, "fw": "0.12.0", "proto": proto})
        return ws

    async def until(self, ws, t, n=40):
        for _ in range(n):
            m = json.loads((await ws.receive(timeout=2)).data)
            if m["t"] == t:
                return m
        raise AssertionError(f"no {t}")

    async def test_home_assistant_list_and_tick(self):
        await self.client.put("/api/displays/p4-a", json={"name": "Sam", "pages": [
            {"name": "Jobs", "tiles": [{"entity": "todo.chores", "page": True}]}]})
        ws = await self.connect("p4-a")
        lay = await self.until(ws, "layout")
        self.assertEqual((lay["pages"][0]["tiles"][0]["k"], lay["pages"][0]["tiles"][0]["w"]), ("todo", 4))
        td = await self.until(ws, "todo")
        self.assertEqual((td["cn"], td["ce"]), (["Chores"], ["todo.chores"]))
        self.assertEqual(td["l"][0]["t"], "Empty the dishwasher")       # yesterday's: first
        self.assertEqual((td["l"][-1]["t"], td["l"][-1]["s"]), ("Spelling list", 1))    # done: at the bottom
        await ws.send_json({"t": "todo", "e": "todo.chores", "i": "c2", "a": "done"})
        td = await self.until(ws, "todo")
        self.assertEqual(next(x for x in td["l"] if x["i"] == "c2")["s"], 1)
        self.assertEqual(next(x for x in self.house._todo["todo.chores"] if x["uid"] == "c2")["status"], "completed")

    async def test_pushed_list_tick_goes_out_as_an_event(self):
        r = await self.client.put("/api/todos/push/sam_school", json={"name": "Sam's schoolwork", "rev": 3, "items": [
            {"id": "b2f1", "title": "Maths worksheet", "due": "2026-12-14"},
            {"id": "c7a0", "title": "Read chapter 4"}]})
        self.assertEqual((await r.json())["entity"], "todo.had_sam_school")
        self.assertEqual(self.hub.backend.get("todo.had_sam_school").state, "2")
        await self.client.put("/api/displays/p4-a", json={"name": "Sam's room", "pages": [
            {"name": "Jobs", "tiles": [{"entity": "todo.had_sam_school"}]}]})
        ws = await self.connect("p4-a")
        td = await self.until(ws, "todo")
        self.assertEqual([x["i"] for x in td["l"]], ["b2f1", "c7a0"])
        await ws.send_json({"t": "todo", "e": "todo.had_sam_school", "i": "b2f1", "a": "done"})
        td = await self.until(ws, "todo")
        self.assertEqual(td["l"][-1]["s"], 1)                           # done: at the bottom
        ev, data = self.events[-1]
        self.assertEqual((ev, data["item"], data["action"], data["rev"], data["display_name"], data["list"]),
                         ("had_todo", "b2f1", "done", 3, "Sam's room", "todo.had_sam_school"))
        self.assertEqual(self.hub.backend.get("todo.had_sam_school").state, "1")

    async def test_long_list_fits_the_display(self):
        items = [{"id": f"k{i:02d}", "title": f"Assignment {i} " + "x" * 50, "due": f"2026-11-{1 + i % 28:02d}"}
                 for i in range(39)]
        await self.client.put("/api/todos/push/kyle_school", json={"name": "Kyle school", "rev": 1, "items": items})
        await self.client.put("/api/displays/p4-a", json={"name": "Living room", "pages": [
            {"name": "Jobs", "tiles": [{"entity": "todo.had_kyle_school", "page": True}]}]})
        ws = await self.connect("p4-a")                  # old firmware: 30 items, 8 KB
        td = await self.until(ws, "todo")
        self.assertEqual((len(td["l"]), td["o"], td["m"]), (30, 39, 9))
        self.assertEqual(td["l"][0]["d"], min(x["d"] for x in td["l"]))  # the most overdue first
        await ws.close()
        ws = await self.client.ws_connect("/ws")       # says it holds 80 in 32 KB
        await ws.send_json({"t": "hello", "id": "p4-a", "name": "p4-a", "fw": "0.12.11", "proto": 8,
                            "tdi": 80, "mm": 32768})
        td = await self.until(ws, "todo")
        self.assertEqual((len(td["l"]), td["o"], "m" in td), (39, 39, False))
        await ws.close()
        ws = await self.client.ws_connect("/ws")       # 80 items, but a small message: trimmed to fit
        await ws.send_json({"t": "hello", "id": "p4-a", "name": "p4-a", "fw": "0.12.11", "proto": 8,
                            "tdi": 80, "mm": 2048})
        td = await self.until(ws, "todo")
        self.assertLess(len(json.dumps(td, separators=(",", ":"))), 2048)
        self.assertEqual(td["m"], 39 - len(td["l"]))

    async def test_a_display_only_ticks_its_own_lists(self):
        await self.client.put("/api/todos/push/other", json={"items": [{"id": "a", "title": "x"}]})
        await self.client.put("/api/displays/p4-a", json={"name": "Sam", "pages": [
            {"name": "Jobs", "tiles": [{"entity": "todo.chores"}]}]})
        ws = await self.connect("p4-a")
        await ws.send_json({"t": "todo", "e": "todo.had_other", "i": "a", "a": "done"})
        err = await self.until(ws, "error")
        self.assertIn("not on this display", err["msg"])

    async def test_a_combined_tile_has_its_own_key(self):
        await self.client.put("/api/todos/push/a", json={"items": [{"id": "1", "title": "x"}]})
        await self.client.put("/api/todos/push/b", json={"items": [{"id": "2", "title": "y"}]})
        await self.client.put("/api/displays/p4-a", json={"name": "Sam", "pages": [
            {"name": "One", "tiles": [{"entity": "todo.had_a", "also": ["todo.had_b"]}, {"entity": "todo.had_a"}]}]})
        ws = await self.connect("p4-a")
        lay = await self.until(ws, "layout")
        keys = [t["e"] for t in lay["pages"][0]["tiles"]]
        self.assertTrue(keys[0].startswith("todo.had_a#") and keys[1] == "todo.had_a")
        got = {}
        for _ in range(30):
            m = json.loads((await ws.receive(timeout=2)).data)
            if m["t"] in ("todo", "state") and m["e"] == keys[0]:
                got[m["t"]] = m
            if len(got) == 2:
                break
        self.assertEqual((len(got["todo"]["l"]), got["state"]["ok"]), (2, True))

    async def test_old_firmware_gets_no_todo_tile(self):
        await self.client.put("/api/displays/cyd-a", json={"name": "Hall", "pages": [
            {"name": "Day", "tiles": [{"entity": "todo.chores"}, {"entity": "tool.clock"}]}]})
        ws = await self.connect("cyd-a", proto=7)
        lay = await self.until(ws, "layout")
        self.assertEqual([t["k"] for t in lay["pages"][0]["tiles"]], ["clock"])


    async def test_mqtt_push_and_remove(self):
        from had_hub.mqtt import MqttBridge
        bridge = MqttBridge.__new__(MqttBridge)
        bridge.prefix, bridge.hub = "had", self.hub
        await bridge.handle("had/todo/sam_chores", json.dumps({"name": "Chores", "rev": 1, "items": [
            {"id": "x", "title": "Bins", "due": "2026-12-14"}]}).encode(), retained=True)
        self.assertEqual(self.hub.backend.get("todo.had_sam_chores").attributes["friendly_name"], "Chores")
        await bridge.handle("had/todo/sam_chores/event", b'{"item": "x"}')    # the hub's own: not a list
        self.assertNotIn("todo.had_sam_chores_event", self.hub.todos.pushed)
        await bridge.handle("had/todo/sam_chores", b"", retained=True)
        self.assertIsNone(self.hub.backend.get("todo.had_sam_chores"))


if __name__ == "__main__":
    unittest.main()
