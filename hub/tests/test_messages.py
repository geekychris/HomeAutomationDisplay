import json
import tempfile
import unittest
from pathlib import Path

from aiohttp.test_utils import TestClient, TestServer

from had_hub import entities as E
from had_hub.backends.mock import MockBackend
from had_hub.feeds import Feeds, WithFeeds
from had_hub.messages import Messages, parse_payload
from had_hub.mqtt import MqttBridge, parse_url
from had_hub.registry import ConfigError, Registry
from had_hub.server import Hub, make_app


class StoreTests(unittest.TestCase):
    def test_severity_defaults_and_overrides(self):
        ms = Messages(None)
        m = ms.add({"text": "Garage open", "severity": "warning"})
        self.assertEqual((m["popup"], m["ack"], m["seconds"], m["list"]), (True, True, 60, True))
        m = ms.add({"text": "FYI", "popup": True, "seconds": 5, "list": False})
        self.assertEqual((m["severity"], m["popup"], m["seconds"], m["list"], m["ack"]), ("info", True, 5, False, False))
        with self.assertRaises(ConfigError):
            ms.add({"text": "x", "severity": "dire"})
        with self.assertRaises(ConfigError):
            ms.add({"severity": "info"})

    def test_speaking_pops_up(self):
        ms = Messages(None)
        self.assertTrue(ms.add({"text": "Dinner is ready", "speak": True})["popup"])    # info, but spoken
        self.assertFalse(ms.add({"text": "x", "speak": True, "popup": False})["popup"])
        self.assertFalse(ms.add({"text": "y"})["popup"])

    def test_same_id_replaces_and_asks_again(self):
        ms = Messages(None)
        ms.add({"id": "garage", "text": "Open", "severity": "warning"})
        ms.ack("garage", "Kitchen")
        m = ms.add({"id": "garage", "text": "Still open", "severity": "warning"})
        self.assertEqual(len(ms.items), 1)
        self.assertIsNone(m["acked"])
        self.assertEqual([x["id"] for x in ms.unacked()], ["garage"])

    def test_expire_and_keep(self):
        ms = Messages(None)
        m = ms.add({"text": "soon gone", "expires": 10})
        self.assertEqual(ms.expire(now=m["ts"] + 5), [])
        self.assertEqual([x["id"] for x in ms.expire(now=m["ts"] + 11)], [m["id"]])

    def test_saved_with_defaults(self):
        with tempfile.TemporaryDirectory() as d:
            ms = Messages(Path(d) / "messages.json")
            ms.set_defaults({"info": {"popup": True, "seconds": 3}})
            ms.add({"id": "a", "text": "hello"})
            again = Messages(Path(d) / "messages.json")
            self.assertEqual(again.get("a")["text"], "hello")
            self.assertTrue(again.defaults["info"]["popup"])
            with self.assertRaises(ConfigError):
                again.set_defaults({"info": {"colour": "red"}})

    def test_payloads(self):
        self.assertEqual(parse_payload(b"warning: Garage open"), {"severity": "warning", "text": "Garage open"})
        self.assertEqual(parse_payload("[critical] Leak!"), {"severity": "critical", "text": "Leak!"})
        self.assertEqual(parse_payload("Dinner is ready"), {"text": "Dinner is ready"})
        self.assertEqual(parse_payload('{"text":"x","severity":"notice"}')["severity"], "notice")
        with self.assertRaises(ConfigError):
            parse_payload("{bad")

    def test_broker_url(self):
        b = parse_url("mqtt://hub:p%40ss@192.168.1.82")
        self.assertEqual((b["host"], b["port"], b["username"], b["password"]), ("192.168.1.82", 1883, "hub", "p@ss"))
        self.assertTrue(parse_url("mqtts://h:8884")["ssl"])
        with self.assertRaises(ValueError):
            parse_url("http://h")

    def test_messages_tile(self):
        self.assertEqual(E.tile_kind("tool.messages"), "messages")


class FiringMock(MockBackend):
    def __init__(self):
        super().__init__(tick=0, seed=1)
        self.fired = []
        self._events = []

    def subscribe_alerts(self, listener):
        self._events.append(listener)

    def send_event(self, data):
        for listener in self._events:
            listener(data)

    async def fire_event(self, event, data):
        self.fired.append((event, data))


class FakeBridge(MqttBridge):
    """The bridge without a broker: what it would publish."""

    def __init__(self):
        super().__init__(None)
        self.out = []
        self._client = object()

    def publish(self, topic, payload, retain=False):
        self.out.append((topic, payload, retain))


class HubTests(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.house = FiringMock()
        self.bridge = FakeBridge()
        self.hub = Hub(WithFeeds(self.house, Feeds({})), Registry(None), mqtt=self.bridge)
        self.client = TestClient(TestServer(make_app(self.hub)))
        await self.client.start_server()

    async def asyncTearDown(self):
        await self.client.close()

    async def connect(self, display_id, proto=4):
        ws = await self.client.ws_connect("/ws")
        await ws.send_json({"t": "hello", "id": display_id, "name": display_id, "fw": "0.9.0",
                            "proto": proto, "aud": 1})
        await self.until(ws, "layout")
        if proto >= 4:
            await self.until(ws, "msgs")
        return ws

    async def until(self, ws, t, n=30):
        for _ in range(n):
            m = json.loads((await ws.receive(timeout=2)).data)
            if m["t"] == t:
                return m
        raise AssertionError(f"no {t}")

    async def test_list_popup_and_old_firmware(self):
        a = await self.connect("p4-a")
        old = await self.connect("cyd-old", proto=3)
        r = await self.client.post("/api/messages", json={"text": "Garage open", "severity": "warning",
                                                          "title": "Garage"})
        self.assertEqual(r.status, 200)
        lst = await self.until(a, "msgs")
        self.assertEqual([(x["msg"], x["sv"], x["ack"], x["ad"]) for x in lst["l"]], [("Garage open", 2, 1, 0)])
        pop = await self.until(a, "pop")
        self.assertEqual((pop["ttl"], pop["s"], pop["ack"], pop["snd"]), ("Garage", 60, 1, "chime"))
        al = await self.until(old, "alert")             # 0.8 firmware: its banner
        self.assertEqual((al["ttl"], al["msg"]), ("Garage", "Garage open"))

    async def test_list_only_and_popup_only(self):
        a = await self.connect("p4-a")
        await self.hub.post_message({"text": "quiet", "popup": False})
        self.assertEqual((await self.until(a, "msgs"))["l"][0]["msg"], "quiet")
        await self.hub.post_message({"text": "just a popup", "popup": True, "list": False})
        lst = await self.until(a, "msgs")
        self.assertEqual([x["msg"] for x in lst["l"]], ["quiet"])
        self.assertEqual((await self.until(a, "pop"))["msg"], "just a popup")

    async def test_ack_on_one_display_clears_everywhere(self):
        await self.client.put("/api/displays/p4-a", json={"name": "Kitchen", "pages": []})
        a = await self.connect("p4-a")
        b = await self.connect("p4-b")
        r = await self.hub.post_message({"id": "leak", "text": "Water under the sink", "severity": "critical"})
        await self.until(b, "pop")
        await a.send_json({"t": "ack", "id": r["id"]})
        un = await self.until(b, "unpop")
        self.assertEqual(un["id"], "leak")
        self.assertEqual((await self.until(b, "msgs"))["l"][0]["ad"], 1)
        self.assertEqual(self.hub.messages.get("leak")["acked_by"], "Kitchen")
        await self.until(a, "unpop")                     # give the event a turn
        self.assertEqual(self.house.fired[0][0], "had_message_ack")
        self.assertEqual(self.house.fired[0][1]["by"], "Kitchen")
        topics = [t for t, _, _ in self.bridge.out]
        self.assertIn("had/message/leak/ack", topics)
        state = [p for t, p, _ in self.bridge.out if t == "had/messages/state"][-1]
        self.assertEqual(state["unacked"], 0)

    async def test_remove_from_a_display(self):
        a = await self.connect("p4-a")
        b = await self.connect("p4-b")
        await self.hub.post_message({"id": "one", "text": "first", "severity": "warning"})
        await self.hub.post_message({"id": "two", "text": "second"})
        await self.hub.post_message({"id": "hall", "text": "not for a", "displays": "p4-b"})
        self.hub.ack_message("one", by="test")
        await a.send_json({"t": "del", "id": "acked"})
        while "one" in self.hub.messages.items:
            await self.until(b, "unpop")
        await a.send_json({"t": "del", "id": "hall"})          # not its message: refused
        await a.send_json({"t": "del", "id": "two"})
        while (await self.until(b, "unpop"))["id"] != "two":
            pass
        self.assertEqual(list(self.hub.messages.items), ["hall"])

    async def test_targeted_and_reconnect_pops_again(self):
        await self.client.put("/api/displays/p4-a", json={"name": "Kitchen", "pages": []})
        await self.hub.post_message({"text": "for the kitchen", "severity": "warning", "displays": "kitchen"})
        await self.hub.post_message({"text": "for the hall", "severity": "warning", "displays": ["hall"]})
        a = await self.connect("p4-a")                   # it was off: it gets the list, and the popup again
        pop = await self.until(a, "pop")
        self.assertEqual(pop["msg"], "for the kitchen")
        self.assertEqual([x["msg"] for x in self.hub.msgs_msg("p4-a")["l"]], ["for the kitchen"])

    async def test_event_mqtt_and_api(self):
        a = await self.connect("p4-a")
        self.house.send_event({"_event": "had_message", "text": "from an automation", "severity": "notice"})
        self.assertEqual((await self.until(a, "pop"))["msg"], "from an automation")
        await self.bridge.handle("had/message/p4-a", b"critical: Smoke in the hall")
        pop = await self.until(a, "pop")
        self.assertEqual((pop["sv"], pop["msg"], pop["s"]), (3, "Smoke in the hall", 0))
        await self.bridge.handle("had/message", b"retained junk", retained=True)
        self.assertEqual(len(self.hub.messages.items), 2)
        await self.bridge.handle("had/ack", b"all")
        self.assertEqual(self.hub.messages.unacked(), [])
        r = await self.client.get("/api/messages")
        body = await r.json()
        self.assertEqual(len(body["messages"]), 2)
        r = await self.client.delete("/api/messages?which=acked")
        self.assertEqual(len((await r.json())["removed"]), 1)    # the notice needed no ack, so it stays
        r = await self.client.post("/api/messages/nope/ack")
        self.assertEqual(r.status, 404)
        r = await self.client.put("/api/messages/defaults", json={"info": {"popup": True}})
        self.assertEqual(r.status, 200)
        self.assertTrue(self.hub.messages.defaults["info"]["popup"])

    async def test_discovery(self):
        await self.client.put("/api/displays/p4-a", json={"name": "Kitchen", "pages": []})
        self.bridge.hub = self.hub
        await self.bridge.announce()
        cfgs = {t: p for t, p, retain in self.bridge.out if t.startswith("homeassistant/")}
        self.assertEqual(cfgs["homeassistant/notify/had_hub/message/config"]["command_topic"], "had/message")
        self.assertEqual(cfgs["homeassistant/notify/had_hub/message_p4_a/config"]["name"], "Message to Kitchen")
        self.assertIn("homeassistant/button/had_hub/ack_all/config", cfgs)
        n = len(self.bridge.out)
        await self.bridge.announce()                     # nothing new
        self.assertEqual(len(self.bridge.out), n)


if __name__ == "__main__":
    unittest.main()
