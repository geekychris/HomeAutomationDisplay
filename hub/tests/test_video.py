"""Video: the library, asking displays to play, tiles, and the stream the
hub converts with ffmpeg."""
import asyncio
import json
import shutil
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

from aiohttp.test_utils import TestClient, TestServer

from had_hub import entities as E
from had_hub import videos as V
from had_hub.backends.mock import MockBackend
from had_hub.feeds import Feeds, WithFeeds
from had_hub.mqtt import video_payload
from had_hub.registry import ConfigError, Registry
from had_hub.server import Hub, make_app

P4 = {"t": "hello", "id": "p4-big", "name": "p4", "fw": "0.13.0", "proto": 9, "w": 1024, "h": 600,
      "aud": 1, "vid": 1, "vw": 1024, "vh": 600, "vfps": 20}
CYD = {"t": "hello", "id": "cyd-small", "name": "cyd", "fw": "0.13.0", "proto": 9, "w": 320, "h": 240,
       "aud": 0, "vid": 1, "vw": 320, "vh": 240, "vfps": 10, "v444": 1}
OLD = {"t": "hello", "id": "cyd-old", "name": "old", "fw": "0.12.11", "proto": 8, "w": 320, "h": 240}

SALT = {"name": "Add salt to the softener", "url": "https://nas.local/videos/salt.mp4",
        "about": "Lift the lid, pour two bags"}


def avi_chunks(data: bytes):
    """The chunks of an AVI's movi list, as the firmware reads them: (id, size)."""
    i = data.find(b"movi")
    assert i > 0, "no movi list"
    p, out = i + 4, []
    while p + 8 <= len(data):
        cc, n = data[p:p + 4], struct.unpack("<I", data[p + 4:p + 8])[0]
        if cc == b"idx1":
            break
        out.append((cc, n))
        p += 8 + n + (n & 1)
    return out


class LibraryTests(unittest.TestCase):
    def test_ids_from_names_and_no_repeats(self):
        lib = V.validate_library([SALT, {"name": "Add salt to the softener", "url": "http://x/2.mp4"},
                                  {"url": "rtsp://cam.local/stream1"}])
        self.assertEqual([v["id"] for v in lib], ["add_salt_to_the_softener", "add_salt_to_the_softener_2", "stream1"])
        self.assertEqual(lib[0]["about"], "Lift the lid, pour two bags")

    def test_only_network_urls(self):
        for bad in ("file:///etc/passwd", "/etc/passwd", "concat:a|b", "ftp://x/y.mp4", "http://"):
            with self.assertRaises(V.VideoError, msg=bad):
                V.validate_library([{"name": "x", "url": bad}])

    def test_find(self):
        lib = V.validate_library([SALT, {"name": "Intro", "url": "http://x/intro.mp4"}])
        self.assertEqual(V.find(lib, "intro")["name"], "Intro")
        self.assertEqual(V.find(lib, "INTRO")["name"], "Intro")
        self.assertEqual(V.find(lib, "video.add_salt_to_the_softener")["name"], SALT["name"])
        self.assertEqual(V.find(lib, 2)["name"], "Intro")
        self.assertIsNone(V.find(lib, "nope"))
        self.assertIsNone(V.find(lib, 3))

    def test_params_per_display(self):
        big = V.params_for(P4)
        self.assertEqual((big["w"], big["h"], big["fps"], big["s"], big["a"]), (1024, 592, 20, 420, 1))
        small = V.params_for(CYD)
        self.assertEqual((small["w"], small["h"], small["fps"], small["s"], small["a"]), (320, 240, 10, 444, 0))
        self.assertGreater(small["q"], big["q"])         # smaller frames for the small board
        self.assertEqual(V.params_for(P4, fps=50)["fps"], 20)   # never more than the display wants
        self.assertEqual(V.parse_query({"w": "99999", "h": "-3", "fps": "x", "q": "1", "s": "444", "a": "1"}),
                         {"w": 1920, "h": 64, "fps": 15, "q": 2, "s": 444, "a": 1})

    def test_ffmpeg_args(self):
        p = V.params_for(P4)
        a = V.ffmpeg_args("https://nas.local/v.mp4", p, start=30, loop=True)
        self.assertEqual(a[a.index("-ss") + 1], "30")
        self.assertIn("-stream_loop", a)
        self.assertIn("-reconnect", a)
        self.assertEqual(a[a.index("-i") + 1], "https://nas.local/v.mp4")
        self.assertIn("pcm_s16le", a)
        self.assertEqual(a[-3:], ["-f", "avi", "-"])
        r = V.ffmpeg_args("rtsp://cam/1", V.params_for(CYD))
        self.assertIn("-an", r)
        self.assertNotIn("-reconnect", r)
        self.assertIn("yuvj444p", r[r.index("-vf") + 1])

    def test_tile(self):
        t = E.tile_def("video.salt", V.entity_state({"id": "salt", "name": "Salt", "url": "http://x"}), {}, proto=9)
        self.assertEqual((t["k"], t["ic"], t["n"]), ("video", "video", "Salt"))
        self.assertIsNone(E.tile_def("video.salt", None, {}, proto=8))

    def test_ffmpeg_reasons(self):
        from had_hub.videos import ffmpeg_reason
        self.assertEqual(ffmpeg_reason("[https @ 0x1] Error opening input: Server returned 403 Forbidden (access denied)"),
                         "the source said 403 Forbidden")
        self.assertEqual(ffmpeg_reason("Connection to tcp://10.0.0.9:80 failed: Connection refused"),
                         "the hub can't reach the source")
        self.assertEqual(ffmpeg_reason("x.mp4: Invalid data found when processing input"),
                         "the source isn't a video ffmpeg can read")
        self.assertEqual(ffmpeg_reason(""), "the hub could not convert the video")

    def test_mqtt_payload(self):
        self.assertEqual(video_payload("stop"), {"stop": True})
        self.assertEqual(video_payload("http://x/v.mp4"), {"url": "http://x/v.mp4"})
        self.assertEqual(video_payload("Add salt"), {"video": "Add salt"})
        self.assertEqual(video_payload('{"video": 2, "volume": 30}'), {"video": 2, "volume": 30})
        with self.assertRaises(ConfigError):
            video_payload("{nope")


class VideoHubTests(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.house = MockBackend(tick=0, seed=1)
        self.registry = Registry(None)
        self.hub = Hub(WithFeeds(self.house, Feeds({})), self.registry)
        self.client = TestClient(TestServer(make_app(self.hub)))
        await self.client.start_server()

    async def asyncTearDown(self):
        await self.client.close()

    async def connect(self, hello):
        ws = await self.client.ws_connect("/ws")
        await ws.send_json(hello)
        await self.until(ws, "layout")
        return ws

    async def until(self, ws, t):
        for _ in range(40):
            m = json.loads((await ws.receive(timeout=2)).data)
            if m["t"] == t:
                return m
        raise AssertionError(f"no {t}")

    async def test_library_becomes_entities(self):
        r = await self.client.put("/api/videos", json={"videos": [SALT]})
        self.assertEqual(r.status, 200)
        ents = {e["entity_id"]: e for e in await (await self.client.get("/api/entities")).json()}
        self.assertEqual(ents["video.add_salt_to_the_softener"]["kind"], "video")
        r = await self.client.put("/api/videos", json={"videos": []})
        ents = {e["entity_id"] for e in await (await self.client.get("/api/entities")).json()}
        self.assertNotIn("video.add_salt_to_the_softener", ents)
        r = await self.client.put("/api/videos", json={"videos": [{"name": "x", "url": "file:///etc/passwd"}]})
        self.assertEqual(r.status, 400)

    async def test_play_only_where_video_plays(self):
        await self.client.put("/api/videos", json={"videos": [SALT]})
        big = await self.connect(P4)
        small = await self.connect(CYD)
        await self.connect(OLD)
        r = await self.client.post("/api/video", json={"video": "add salt to the softener", "volume": 40})
        self.assertEqual(sorted((await r.json())["displays"]), ["cyd-small", "p4-big"])
        m = await self.until(big, "video")
        self.assertEqual((m["n"], m["vol"], m["w"], m["h"]), (SALT["name"], 40, 1024, 592))
        self.assertIn("a=1", m["p"])
        self.assertNotIn("src", m)                       # the URL stays on the hub
        s = await self.until(small, "video")
        self.assertIn("s=444", s["p"])
        self.assertIn("a=0", s["p"])
        r = await self.client.post("/api/video/stop", json={"display": "p4-big"})
        self.assertEqual((await r.json())["displays"], ["p4-big"])
        await self.until(big, "vstop")
        r = await self.client.post("/api/video", json={"video": "nope"})
        self.assertEqual(r.status, 400)
        r = await self.client.post("/api/video", json={"url": "file:///etc/passwd"})
        self.assertEqual(r.status, 400)

    async def test_event_from_the_house(self):
        big = await self.connect(P4)
        await self.hub._house_event({"_event": "had_video", "url": "http://nas.local/intro.mp4", "name": "Intro"})
        self.assertEqual((await self.until(big, "video"))["n"], "Intro")
        await self.hub._house_event({"_event": "had_video_stop"})
        await self.until(big, "vstop")

    async def test_tile_plays_on_its_display(self):
        await self.client.put("/api/videos", json={"videos": [SALT]})
        r = await self.client.put("/api/displays/p4-big", json={"name": "Kitchen", "pages": [
            {"name": "How to", "tiles": [{"entity": "video.add_salt_to_the_softener"}]}]})
        self.assertEqual(r.status, 200, await r.text())
        await self.client.put("/api/displays/cyd-old", json={"name": "Hall", "pages": [
            {"name": "How to", "tiles": [{"entity": "video.add_salt_to_the_softener"}]}]})
        ws = await self.client.ws_connect("/ws")
        await ws.send_json(P4)
        lay = await self.until(ws, "layout")
        tile = lay["pages"][0]["tiles"][0]
        self.assertEqual((tile["k"], tile["n"]), ("video", SALT["name"]))
        old = await self.client.ws_connect("/ws")
        await old.send_json(OLD)
        old_lay = await self.until(old, "layout")       # no video there: nothing to show
        self.assertFalse([t for p in old_lay["pages"] for t in p["tiles"]])
        await ws.send_json({"t": "act", "e": "video.add_salt_to_the_softener", "a": "press"})
        self.assertEqual((await self.until(ws, "video"))["n"], SALT["name"])
        await ws.send_json({"t": "act", "e": "video.other", "a": "press"})
        self.assertIn("not on this display", (await self.until(ws, "error"))["msg"])

    async def test_report_fires_an_event(self):
        fired = []

        async def fire(event, data):
            fired.append((event, data))
        self.house.fire_event = fire
        big = await self.connect(P4)
        await big.send_json({"t": "vid", "st": "end", "n": "Intro"})
        for _ in range(50):
            if fired:
                break
            await asyncio.sleep(0.02)
        self.assertEqual(fired, [("had_video_done", {"display": "p4-big", "name": "Intro", "state": "end",
                                                     "message": ""})])

    async def test_unknown_stream(self):
        r = await self.client.get("/video/vdeadbeef.avi")
        self.assertEqual(r.status, 404)


@unittest.skipUnless(shutil.which("ffmpeg"), "needs ffmpeg")
class StreamTests(unittest.IsolatedAsyncioTestCase):
    """The real thing: ffmpeg converts a clip served over HTTP, and the AVI
    that comes out is what the firmware's demuxer expects."""

    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.clip = Path(cls.tmp.name) / "clip.mp4"
        subprocess.run(["ffmpeg", "-loglevel", "error", "-f", "lavfi", "-i", "testsrc2=size=1280x720:rate=30",
                        "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000", "-t", "2",
                        "-c:v", "libx264", "-pix_fmt", "yuv420p", "-c:a", "aac", str(cls.clip)], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    async def asyncSetUp(self):
        from aiohttp import web
        files = web.Application()
        files.router.add_static("/", self.tmp.name)
        self.files = TestServer(files)
        await self.files.start_server()
        self.hub = Hub(WithFeeds(MockBackend(tick=0, seed=1), Feeds({})), Registry(None))
        self.client = TestClient(TestServer(make_app(self.hub)))
        await self.client.start_server()

    async def asyncTearDown(self):
        await self.client.close()
        await self.files.close()

    async def fetch(self, hello, path="/clip.mp4", status=200):
        ws = await self.client.ws_connect("/ws")
        await ws.send_json(hello)
        for _ in range(40):
            if json.loads((await ws.receive(timeout=2)).data)["t"] == "layout":
                break
        self.hub.video({"url": str(self.files.make_url(path)), "display": hello["id"]})
        for _ in range(40):
            m = json.loads((await ws.receive(timeout=2)).data)
            if m["t"] == "video":
                break
        r = await self.client.get(m["p"])
        self.assertEqual(r.status, status)
        return m, await r.read()

    async def test_p4_gets_sound_and_a_fitted_picture(self):
        m, data = await self.fetch(P4)
        self.assertEqual(data[:4], b"RIFF")
        chunks = avi_chunks(data)
        frames = [n for cc, n in chunks if cc == b"00dc"]
        self.assertGreaterEqual(len(frames), 35)        # 2 s at 20 fps
        self.assertTrue(any(cc == b"01wb" for cc, _ in chunks))
        i = data.find(b"strf")
        self.assertEqual(struct.unpack("<II", data[i + 12:i + 20]), (1024, 576))   # 16:9 in 1024x592
        k = data.find(b"strf", i + 4)
        tag, ch, rate = struct.unpack("<HHI", data[k + 8:k + 16])
        self.assertEqual((tag, ch, rate), (1, 1, 32000))

    async def test_small_board_gets_no_sound(self):
        m, data = await self.fetch(CYD)
        chunks = avi_chunks(data)
        self.assertFalse(any(cc.endswith(b"wb") for cc, _ in chunks))
        frames = [n for cc, n in chunks if cc == b"00dc"]
        self.assertTrue(frames)
        self.assertLess(max(frames), 12 * 1024)          # fits the 2.8" board's frame buffer

    async def test_a_source_that_fails_says_why(self):
        # The display gets an error with a reason it can show, not an
        # empty video it calls unplayable.
        m, data = await self.fetch(P4, "/missing.mp4", status=502)
        self.assertEqual(data.decode(), "the source said 404 Not Found")


if __name__ == "__main__":
    unittest.main()
