import hashlib
import json
import struct
import tempfile
import unittest
from pathlib import Path

from aiohttp.test_utils import TestClient, TestServer

from had_hub import firmware as F
from had_hub.backends.mock import MockBackend
from had_hub.registry import Registry
from had_hub.server import Hub, make_app


def image(board="crowpanel_p4_9", version="0.7.0", tag=True, desc=True, size=4096):
    """A minimal app image: the header byte, the app description where the
    real one sits, and the board tag somewhere in the middle."""
    b = bytearray(size)
    b[0] = F.IMAGE_MAGIC
    if desc:
        struct.pack_into("<I", b, F.APP_DESC_AT, F.APP_DESC_MAGIC)
        v = version.encode()
        b[F.APP_DESC_AT + 16:F.APP_DESC_AT + 16 + len(v)] = v
    if tag:
        t = b"HADBOARD:" + board.encode() + b"\0"
        b[1000:1000 + len(t)] = t
    return bytes(b)


class ImageTests(unittest.TestCase):
    def test_parse(self):
        self.assertEqual(F.parse(image()), ("crowpanel_p4_9", "0.7.0"))
        with self.assertRaisesRegex(F.FirmwareError, "app description"):
            F.parse(image(desc=False))          # a merged image starts with the bootloader
        with self.assertRaisesRegex(F.FirmwareError, "board tag"):
            F.parse(image(tag=False))           # firmware before 0.7.0
        with self.assertRaises(F.FirmwareError):
            F.parse(b"hello")

    def test_versions(self):
        self.assertTrue(F.newer("0.7.0", "0.6.1"))
        self.assertTrue(F.newer("0.10.0", "0.9.9"))
        self.assertFalse(F.newer("0.7.0", "0.7.0"))
        self.assertFalse(F.newer("0.6.1", "0.7.0"))
        self.assertTrue(F.newer("0.7.0", "0.6.1-dirty"))
        self.assertFalse(F.newer("abc", "0.1"))
        self.assertTrue(F.newer("0.1", None))

    def test_store_keeps_newest_per_board(self):
        with tempfile.TemporaryDirectory() as d:
            fw = F.Firmware(Path(d))
            fw.add(image(version="0.7.0"))
            fw.add(image(board="cyd28", version="0.7.0"))
            fw.add(image(version="0.7.1"))
            self.assertEqual({b: i.version for b, i in fw.images.items()},
                             {"crowpanel_p4_9": "0.7.1", "cyd28": "0.7.0"})
            self.assertEqual(sorted(p.name for p in Path(d).glob("*.bin")),
                             ["crowpanel_p4_9-0.7.1.bin", "cyd28-0.7.0.bin"])
            self.assertEqual(F.Firmware(Path(d)).images["crowpanel_p4_9"].version, "0.7.1")
            self.assertIsNone(fw.path("../displays.json"))
            self.assertIsNotNone(fw.path("cyd28-0.7.0.bin"))
            # An image copied in under the release's name is served by that name.
            (Path(d) / "home-automation-display-0.7.2-crowpanel_p4_9-app.bin").write_bytes(image(version="0.7.2"))
            fw.scan()
            self.assertEqual(fw.path("home-automation-display-0.7.2-crowpanel_p4_9-app.bin").name,
                             "home-automation-display-0.7.2-crowpanel_p4_9-app.bin")

    def test_offer(self):
        with tempfile.TemporaryDirectory() as d:
            fw = F.Firmware(Path(d))
            fw.add(image(version="0.7.1"))
            hello = {"ota": 1, "board": "crowpanel_p4_9", "fw": "0.7.0"}
            self.assertEqual(fw.offer(hello).version, "0.7.1")
            self.assertIsNone(fw.offer({**hello, "fw": "0.7.1"}))          # up to date
            self.assertIsNone(fw.offer({**hello, "board": "cyd28"}))      # no image for it
            self.assertIsNone(fw.offer({**hello, "ota": None}))           # firmware without OTA
            self.assertIsNone(fw.offer({**hello, "rb": "0.7.1"}))         # failed there before


class FakeResponse:
    def __init__(self, status, data=b""):
        self.status, self._data = status, data

    async def __aenter__(self):
        return self

    async def __aexit__(self, *a):
        return False

    async def read(self):
        return self._data


class FakeSession:
    def __init__(self, files):
        self.files, self.asked = files, []

    def get(self, url):
        self.asked.append(url)
        return FakeResponse(200, self.files[url]) if url in self.files else FakeResponse(404)


class ReleaseTests(unittest.IsolatedAsyncioTestCase):
    async def test_fetch_release(self):
        url = F.RELEASE_URL.format(version="0.7.0", env="crowpanel_p4_9")
        with tempfile.TemporaryDirectory() as d:
            fw = F.Firmware(Path(d))
            session = FakeSession({url: image(version="0.7.0")})
            self.assertEqual(await fw.fetch_release("0.7.0", session), 1)
            self.assertEqual(len(session.asked), len(F.RELEASE_ENVS))
            self.assertEqual(await fw.fetch_release("0.7.0", session), 0)   # already have it
            fw.add(image(version="0.7.5"))                                  # a newer upload wins
            self.assertEqual(await fw.fetch_release("0.7.0", session), 0)
            self.assertEqual(fw.images["crowpanel_p4_9"].version, "0.7.5")


class UpdateProtocolTests(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.fw = F.Firmware(Path(self.tmp.name))
        self.img = image(version="0.7.1")
        self.fw.add(self.img)

    async def start(self, **kw):
        self.hub = Hub(MockBackend(tick=0, seed=1), Registry(None), firmware=self.fw, **kw)
        self.client = TestClient(TestServer(make_app(self.hub)))
        await self.client.start_server()

    async def asyncTearDown(self):
        await self.client.close()
        self.tmp.cleanup()

    async def connect(self, fw="0.7.0"):
        ws = await self.client.ws_connect("/ws")
        await ws.send_json({"t": "hello", "id": "p4-test", "name": "t", "fw": fw, "proto": 2,
                            "board": "crowpanel_p4_9", "ota": 1, "rst": "task_wdt", "w": 1024, "h": 600})
        return ws

    async def until(self, ws, t):
        for _ in range(20):
            m = json.loads((await ws.receive(timeout=2)).data)
            if m["t"] == t:
                return m
        raise AssertionError(f"no {t}")

    async def test_update_button(self):
        await self.start()
        ws = await self.connect()
        await self.until(ws, "layout")
        displays = await (await self.client.get("/api/displays")).json()
        self.assertEqual(displays[0]["update"], "0.7.1")
        self.assertEqual(displays[0]["info"]["rst"], "task_wdt")
        r = await self.client.post("/api/displays/p4-test/update")
        self.assertEqual(r.status, 200)
        m = await self.until(ws, "ota")
        self.assertEqual((m["ver"], m["size"], m["sha"]),
                         ("0.7.1", len(self.img), hashlib.sha256(self.img).hexdigest()))
        got = await self.client.get(m["path"])
        self.assertEqual(await got.read(), self.img)
        await ws.send_json({"t": "ota", "st": "dl", "pct": 40})
        for _ in range(20):
            displays = await (await self.client.get("/api/displays")).json()
            if displays[0]["ota"] and displays[0]["ota"]["st"] == "dl":
                break
        self.assertEqual(displays[0]["ota"]["pct"], 40)

    async def test_up_to_date_display_gets_nothing(self):
        await self.start()
        ws = await self.connect(fw="0.7.1")
        await self.until(ws, "layout")
        r = await self.client.post("/api/displays/p4-test/update")
        self.assertEqual(r.status, 409)
        self.assertEqual((await (await self.client.get("/api/displays")).json())[0]["update"], None)

    async def test_auto_update(self):
        await self.start(auto_update=True)
        ws = await self.connect()
        self.assertEqual((await self.until(ws, "ota"))["ver"], "0.7.1")

    async def test_upload(self):
        await self.start()
        r = await self.client.post("/api/firmware", data=image(board="cyd28", version="0.7.2"))
        self.assertEqual((r.status, (await r.json())["board"]), (200, "cyd28"))
        r = await self.client.post("/api/firmware", data=image(tag=False))
        self.assertEqual(r.status, 400)
        self.assertIn("board tag", (await r.json())["error"])
        images = (await (await self.client.get("/api/firmware")).json())["images"]
        self.assertEqual({i["board"] for i in images}, {"cyd28", "crowpanel_p4_9"})

    async def test_firmware_is_public_but_admin_is_not(self):
        self.hub = Hub(MockBackend(tick=0, seed=1), Registry(None), firmware=self.fw,
                       admin_allowed=lambda ip: False)
        self.client = TestClient(TestServer(make_app(self.hub)))
        await self.client.start_server()
        self.assertEqual((await self.client.get("/fw/crowpanel_p4_9-0.7.1.bin")).status, 200)
        self.assertEqual((await self.client.get("/api/firmware")).status, 403)
        self.assertEqual((await self.client.get("/fw/nope.bin")).status, 404)


if __name__ == "__main__":
    unittest.main()
