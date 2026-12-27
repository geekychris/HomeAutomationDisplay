import datetime as dt
import json
import time
import unittest

from aiohttp.test_utils import TestClient, TestServer

from had_hub import calendars as C
from had_hub import messages as M
from had_hub.backends.mock import MockBackend
from had_hub.feeds import Feeds, WithFeeds
from had_hub.registry import ConfigError, Registry, validate_layout
from had_hub.server import Hub, make_app

UTC = dt.timezone.utc


class ParseTests(unittest.TestCase):
    def test_forms_of_start_and_end(self):
        tz = UTC
        self.assertEqual(C.parse_when("2026-12-10", tz), (dt.datetime(2026, 12, 10, tzinfo=UTC).timestamp(), True))
        self.assertEqual(C.parse_when("2026-12-10T15:00:00Z", tz)[0], dt.datetime(2026, 12, 10, 15, tzinfo=UTC).timestamp())
        self.assertEqual(C.parse_when({"dateTime": "2026-12-10T15:00:00+00:00"}, tz)[1], False)
        self.assertEqual(C.parse_when(1796944800, tz), (1796944800.0, False))
        self.assertIsNone(C.parse_when("soon", tz))

    def test_normalize(self):
        e = C.normalize({"start": "2026-12-10T10:00:00Z", "summary": "Stand-up"}, UTC)
        self.assertEqual(e["e"] - e["s"], 3600)                 # no end: an hour
        a = C.normalize({"start": "2026-12-10", "end": "2026-12-11", "title": "Holiday"}, UTC)
        self.assertTrue(a["allday"])
        self.assertIsNone(C.normalize({"summary": "no start"}, UTC))

    def test_rules_validated(self):
        with self.assertRaises(ConfigError):
            C.validate_rules([{"match": "x"}])
        r = C.validate_rules([{"calendar": "calendar.work", "match": "Recording"}])[0]
        self.assertEqual((r["style"], r["layout"]), ("on_air", "full"))

    def test_calendar_tile_options(self):
        cfg = validate_layout({"pages": [{"name": "Day", "tiles": [
            {"entity": "calendar.family", "days": 3, "also": "calendar.work", "page": True}]}]})
        t = cfg["pages"][0]["tiles"][0]
        self.assertEqual((t["days"], t["also"], t["page"]), (3, ["calendar.work"], True))
        with self.assertRaises(ConfigError):
            validate_layout({"pages": [{"name": "x", "tiles": [{"entity": "calendar.family", "days": 9}]}]})


class SignTests(unittest.TestCase):
    def test_style_lines_markup_and_times(self):
        now = dt.datetime(2026, 12, 10, 14, 0, tzinfo=UTC).timestamp()
        f = M.sign_fields({"style": "on_air", "text": "Recording\n[red]Quiet[/] until {until}", "until": "15:30"}, now, UTC)
        self.assertEqual(f["sign_title"], "ON AIR")
        self.assertEqual(f["ends"] - now, 90 * 60)
        self.assertEqual(f["lines"][1]["text"], "[#ff3b30]Quiet[/] until 15:30")
        self.assertTrue(f["pulse"])
        late = M.sign_fields({"until": "13:00"}, now, UTC)            # already past: tomorrow
        self.assertEqual(late["ends"] - now, 23 * 3600)
        f = M.sign_fields({"minutes": 30, "layout": "banner", "bg": "teal"}, now, UTC)
        self.assertEqual((f["ends"] - now, f["layout"], f["bg"]), (1800, "banner", "#30b0c7"))
        with self.assertRaises(ConfigError):
            M.sign_fields({"style": "neon"}, now, UTC)
        with self.assertRaises(ConfigError):
            M.sign_fields({"lines": [{"text": "x", "size": "gigantic"}]}, now, UTC)

    def test_sign_is_a_message_with_its_own_defaults(self):
        ms = M.Messages(None)
        m = ms.add({"type": "sign", "style": "quiet", "text": "Baby asleep", "minutes": 60}, tz=UTC)
        self.assertEqual((m["popup"], m["list"], m["ack"], m["sound"]), (False, False, False, "none"))
        self.assertEqual(m["title"], "QUIET PLEASE")
        self.assertTrue(M.active_sign(m, time.time()))
        self.assertEqual(m["expires"], m["ends"])
        later = ms.add({"type": "sign", "id": "later", "text": "x", "from": time.time() + 600}, tz=UTC)
        self.assertFalse(M.active_sign(later, time.time()))


class HubTests(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.house = MockBackend(tick=0, seed=1)
        self.hub = Hub(WithFeeds(self.house, Feeds({})), Registry(None))
        self.client = TestClient(TestServer(make_app(self.hub)))
        await self.client.start_server()

    async def asyncTearDown(self):
        await self.client.close()

    async def connect(self, display_id, proto=5):
        ws = await self.client.ws_connect("/ws")
        await ws.send_json({"t": "hello", "id": display_id, "name": display_id, "fw": "0.10.0", "proto": proto})
        return ws

    async def until(self, ws, t, n=40):
        for _ in range(n):
            m = json.loads((await ws.receive(timeout=2)).data)
            if m["t"] == t:
                return m
        raise AssertionError(f"no {t}")

    async def test_calendar_tile_gets_its_events(self):
        await self.client.put("/api/displays/p4-a", json={"name": "Kitchen", "pages": [
            {"name": "Day", "tiles": [{"entity": "calendar.family", "page": True}]}]})
        ws = await self.connect("p4-a")
        lay = await self.until(ws, "layout")
        tile = lay["pages"][0]["tiles"][0]
        self.assertEqual((tile["k"], tile["w"], tile["d"]), ("calendar", 4, 1))
        cal = await self.until(ws, "cal")
        self.assertEqual(cal["cn"], ["Family"])
        titles = [e["t"] for e in cal["l"]]
        self.assertIn("Recording: podcast", titles)
        self.assertEqual(sum(e["a"] for e in cal["l"]), 1)            # one all-day event

    async def test_old_firmware_gets_no_calendar_tile(self):
        await self.client.put("/api/displays/cyd-a", json={"name": "Hall", "pages": [
            {"name": "Day", "tiles": [{"entity": "calendar.family"}, {"entity": "tool.clock"}]}]})
        ws = await self.connect("cyd-a", proto=4)
        lay = await self.until(ws, "layout")
        self.assertEqual([t["k"] for t in lay["pages"][0]["tiles"]], ["clock"])

    async def test_pushed_calendar(self):
        now = time.time()
        r = await self.client.put("/api/calendars/push/studio", json={"name": "Studio", "events": [
            {"start": now - 600, "end": now + 600, "summary": "Live show"}]})
        self.assertEqual((await r.json())["entity"], "calendar.had_studio")
        e = self.hub.backend.get("calendar.had_studio")
        self.assertEqual((e.state, e.attributes["message"]), ("on", "Live show"))
        r = await self.client.get("/api/calendars")
        self.assertIn("calendar.had_studio", [c["entity"] for c in (await r.json())["calendars"]])

    async def test_signs_reach_displays_and_go(self):
        ws = await self.connect("p4-a")
        first = await self.until(ws, "signs")
        self.assertEqual(first["l"], [])
        r = await self.client.post("/api/messages", json={"type": "sign", "id": "onair", "style": "on_air",
                                                          "text": "Recording\nuntil {until}", "minutes": 30})
        self.assertEqual(r.status, 200)
        s = await self.until(ws, "signs")
        sign = s["l"][0]
        self.assertEqual((sign["id"], sign["ttl"], sign["pl"], sign["lay"]), ("onair", "ON AIR", 1, 0))
        self.assertEqual(sign["ln"][0]["t"], "Recording")
        self.assertEqual(sign["bg"], 0x7a0b0b)
        await self.client.post("/api/messages", json={"id": "onair", "clear": True})
        self.assertEqual((await self.until(ws, "signs"))["l"], [])

    async def test_quick_start_from_a_display(self):
        await self.client.put("/api/displays/p4-a", json={"name": "Studio door", "pages": [
            {"name": "x", "tiles": [{"entity": "tool.signs"}]}]})
        ws = await self.connect("p4-a", proto=6)
        lay = await self.until(ws, "layout")
        self.assertEqual(lay["pages"][0]["tiles"][0]["k"], "signs")
        await self.until(ws, "signs")
        await ws.send_json({"t": "sign", "style": "on_air", "minutes": 30})
        sign = (await self.until(ws, "signs"))["l"][0]
        self.assertEqual((sign["id"], sign["ttl"]), ("quick-on_air", "ON AIR"))
        self.assertEqual(self.hub.messages.get("quick-on_air")["source"], "Studio door")
        await ws.send_json({"t": "del", "id": "quick-on_air"})          # End, from the panel
        self.assertEqual((await self.until(ws, "signs"))["l"], [])
        await ws.send_json({"t": "sign", "style": "disco", "minutes": 5})
        self.assertIn("not a sign", (await self.until(ws, "error"))["msg"])

    async def test_sign_on_this_display_only(self):
        for d in ("p4-a", "p4-b"):
            await self.client.put(f"/api/displays/{d}", json={"name": d, "pages": [
                {"name": "x", "tiles": [{"entity": "tool.signs"}]}]})
        ws = await self.connect("p4-a", proto=10)
        self.assertEqual((await self.until(ws, "layout"))["sh"], 1)
        await self.until(ws, "signs")
        await ws.send_json({"t": "sign", "preset": "call", "minutes": 30, "here": 1})
        sign = (await self.until(ws, "signs"))["l"][0]
        self.assertEqual(sign["id"], "here-p4-a")
        m = self.hub.messages.get("here-p4-a")
        self.assertEqual(m["displays"], ["p4-a"])
        self.assertEqual(self.hub.signs_msg("p4-b")["l"], [])
        # Every display: a sign of its own, beside this one's.
        await ws.send_json({"t": "sign", "style": "quiet", "minutes": 10})
        await self.until(ws, "signs")
        self.assertEqual([x["id"] for x in self.hub.signs_msg("p4-b")["l"]], ["quick-quiet"])
        self.assertEqual(len(self.hub.signs_msg("p4-a")["l"]), 2)

    async def test_older_display_gets_no_here_flag(self):
        await self.client.put("/api/displays/p4-a", json={"name": "a", "pages": [
            {"name": "x", "tiles": [{"entity": "tool.signs"}]}]})
        ws = await self.connect("p4-a", proto=9)
        self.assertNotIn("sh", await self.until(ws, "layout"))

    async def test_ready_made_signs(self):
        await self.client.put("/api/displays/p4-a", json={"name": "Office", "pages": [
            {"name": "x", "tiles": [{"entity": "tool.signs"}]}]})
        ws = await self.connect("p4-a", proto=7)
        lay = await self.until(ws, "layout")
        keys = [p["k"] for p in lay["sp"]]
        self.assertIn("call", keys)
        self.assertIn("grumpy", keys)
        await self.until(ws, "signs")
        await ws.send_json({"t": "sign", "preset": "call", "minutes": 30})
        sign = (await self.until(ws, "signs"))["l"][0]
        self.assertEqual((sign["id"], sign["ttl"]), ("sign-call", "ON A CALL"))
        self.assertTrue(sign["ln"][1]["t"].startswith("until "))
        # Until ended: the "until {until}" line is left out.
        await ws.send_json({"t": "sign", "preset": "dnd", "minutes": 0})
        sign = (await self.until(ws, "signs"))["l"][-1]
        self.assertEqual((sign["ttl"], sign["ln"]), ("DO NOT DISTURB", []))
        # From Home Assistant: the preset by name.
        r = await self.client.post("/api/messages", json={"preset": "grumpy", "minutes": 10})
        self.assertEqual((await r.json())["id"], "sign-grumpy")
        r = await self.client.post("/api/messages", json={"preset": "nope"})
        self.assertEqual(r.status, 400)
        # Edited on the admin page: displays get the new list.
        r = await self.client.put("/api/signs/presets", json=[
            {"key": "nap", "label": "Nap time", "style": "quiet", "title": "SHH", "text": "Nap until {until}"}])
        self.assertEqual(r.status, 200)
        lay = await self.until(ws, "layout")
        self.assertEqual(lay["sp"][0]["n"], "Nap time")
        r = await self.client.put("/api/signs/presets", json=[{"key": "a b", "style": "quiet"}])
        self.assertEqual(r.status, 400)

    async def test_rule_shows_a_sign_while_an_event_is_on(self):
        now = time.time()
        self.hub.pushed_calendar("studio", [{"start": now - 60, "end": now + 1800, "summary": "Recording: podcast"},
                                            {"start": now + 3600, "end": now + 7200, "summary": "Lunch"}])
        ws = await self.connect("p4-a")
        await self.until(ws, "signs")
        r = await self.client.put("/api/calendars/rules", json=[
            {"calendar": "calendar.had_studio", "match": "recording", "style": "on_air", "text": "{title}\nuntil {end}"}])
        self.assertEqual(r.status, 200)
        sign = (await self.until(ws, "signs"))["l"][0]
        self.assertEqual(sign["ln"][0]["t"], "Recording: podcast")
        self.assertTrue(sign["ln"][1]["t"].startswith("until "))
        self.hub.pushed_calendar("studio", [])                  # the event was cancelled
        await self.hub.apply_rules()
        self.assertEqual((await self.until(ws, "signs"))["l"], [])


if __name__ == "__main__":
    unittest.main()
