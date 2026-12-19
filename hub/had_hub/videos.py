"""Video on the displays: a library of videos, and converting any of them
(or any URL) into something a display can play as it arrives.

A video is anything ffmpeg can read: an MP4, WebM or MOV file on a web
server or NAS, an HLS or DASH stream, a camera's RTSP feed. The hub
converts it as it plays into an AVI of JPEG frames (MJPEG) and 16-bit PCM
sound, sized for the display that asked, which the firmware plays without
a video codec of its own. MJPEG is what the ESP32-P4's hardware JPEG
decoder takes, and the small boards decode it in software.

The library is a list of {"id", "name", "url", "about"}, kept by the
registry. Each video is an entity of the hub's own, `video.<id>`, so it can
go on a page as a tile: tap it and it plays (firmware 0.13.0).

Displays say in their hello whether they play video and how big:
    "vid": 1            plays video (protocol 9)
    "vw", "vh"          the largest picture, in pixels (the screen)
    "vfps"              the most frames a second it wants
    "v444": 1           wants 4:4:4 JPEGs (the small boards: smaller MCUs)
    "vkb"               the largest frame it takes, in KB
"""
from __future__ import annotations

import re
from urllib.parse import urlparse

from .entities import EntityState

DOMAIN = "video"
MAX_VIDEOS = 64
MAX_NAME = 47
MAX_ABOUT = 200
VIDEO_ID = re.compile(r"^[a-z0-9_]{1,40}$")
SCHEMES = ("http", "https", "rtsp", "rtmp")
AUDIO_RATE = 32000
# What a display gets unless its hello says otherwise.
DEFAULT_FPS = 15
MAX_FPS = 30
MIN_SIDE, MAX_SIDE = 64, 1920


class VideoError(ValueError):
    pass


def slug(text: str) -> str:
    s = re.sub(r"[^a-z0-9]+", "_", text.casefold()).strip("_")
    return s[:40] or "video"


def check_url(url) -> str:
    """A URL ffmpeg may open for a display: http(s), rtsp or rtmp only (no
    files on the hub's own disk, no other protocols)."""
    url = str(url or "").strip()
    p = urlparse(url)
    if p.scheme not in SCHEMES or not p.netloc:
        raise VideoError(f"the video URL must start with {', '.join(s + '://' for s in SCHEMES)}")
    if any(c in url for c in "\n\r\t "):
        raise VideoError("the video URL has spaces in it")
    return url


def validate_library(videos) -> list[dict]:
    if not isinstance(videos, list):
        raise VideoError("videos must be a list")
    if len(videos) > MAX_VIDEOS:
        raise VideoError(f"at most {MAX_VIDEOS} videos")
    out, seen = [], set()
    for v in videos:
        if not isinstance(v, dict):
            raise VideoError("each video is an object with a name and a url")
        name = str(v.get("name") or "").strip()[:MAX_NAME]
        url = check_url(v.get("url"))
        vid = str(v.get("id") or "").strip() or slug(name or url.rsplit("/", 1)[-1])
        if not VIDEO_ID.match(vid):
            raise VideoError(f"{vid!r}: a video id is lower-case letters, digits and _")
        base, n = vid, 2
        while vid in seen:                    # two with the same name: video_2, video_3...
            vid = f"{base[:37]}_{n}"
            n += 1
        seen.add(vid)
        item = {"id": vid, "name": name or vid.replace("_", " ").capitalize(), "url": url}
        about = str(v.get("about") or "").strip()[:MAX_ABOUT]
        if about:
            item["about"] = about
        out.append(item)
    return out


def entity_id(video: dict) -> str:
    return f"{DOMAIN}.{video['id']}"


def entity_state(video: dict) -> EntityState:
    """The library entry as an entity, so the admin page lists it and a tile
    can show it."""
    attrs = {"friendly_name": video["name"], "url": video["url"]}
    if video.get("vault"):
        attrs["vault"] = video["vault"]
    if video.get("about"):
        attrs["about"] = video["about"]
    return EntityState(entity_id(video), "idle", attrs)


def find(library: list[dict], key) -> dict | None:
    """A library video by id, entity id, name (any case) or number (1 is the
    first)."""
    if key is None or key == "":
        return None
    if isinstance(key, int) or (isinstance(key, str) and key.isdigit()):
        i = int(key) - 1
        return library[i] if 0 <= i < len(library) else None
    k = str(key).strip()
    if k.startswith(DOMAIN + "."):
        k = k[len(DOMAIN) + 1:]
    kf = k.casefold()
    return next((v for v in library if v["id"] == k or v["name"].casefold() == kf), None)


def _int(v, default: int, lo: int, hi: int) -> int:
    try:
        n = int(v)
    except (TypeError, ValueError):
        return default
    return max(lo, min(hi, n))


def box(hello: dict) -> tuple[int, int]:
    """The largest picture a display takes, rounded down to multiples of 16
    (JPEG blocks; the P4's decoder writes whole ones)."""
    w = _int(hello.get("vw") or hello.get("w"), 320, MIN_SIDE, MAX_SIDE)
    h = _int(hello.get("vh") or hello.get("h"), 240, MIN_SIDE, MAX_SIDE)
    return w // 16 * 16, h // 16 * 16


def params_for(hello: dict, quality: int | None = None, fps: int | None = None) -> dict:
    """What to convert to for this display: size, frame rate, JPEG quality
    (ffmpeg's -q:v, 2 best .. 31 smallest), sampling, and sound or not."""
    w, h = box(hello)
    top = _int(hello.get("vfps"), DEFAULT_FPS, 1, MAX_FPS)
    # The small boards hold one frame in internal RAM (12 KB on a 2.8", 16 KB
    # on a 3.5"): a coarser JPEG keeps busy pictures under that.
    q = 6 if w >= 800 else 9 if w * h <= 320 * 240 else 13
    return {
        "w": w, "h": h,
        "fps": _int(fps, top, 1, top) if fps else top,
        "q": _int(quality, 0, 2, 31) or q,
        "s": 444 if hello.get("v444") else 420,
        "a": 1 if hello.get("aud") else 0,
        "kb": _int(hello.get("vkb"), 0, 0, 4096),   # the largest frame it holds (for the video vault)
    }


def query(p: dict) -> str:
    keys = ("w", "h", "fps", "q", "s", "a") + (("kb",) if p.get("kb") else ())
    return "&".join(f"{k}={p[k]}" for k in keys)


def parse_query(q) -> dict:
    """The conversion asked for in /video/<id>.avi?..., kept to safe values."""
    w = _int(q.get("w"), 320, MIN_SIDE, MAX_SIDE) // 16 * 16
    h = _int(q.get("h"), 240, MIN_SIDE, MAX_SIDE) // 16 * 16
    return {"w": w, "h": h, "fps": _int(q.get("fps"), DEFAULT_FPS, 1, MAX_FPS),
            "q": _int(q.get("q"), 8, 2, 31), "s": 444 if str(q.get("s")) == "444" else 420,
            "a": 1 if str(q.get("a")) == "1" else 0, "kb": _int(q.get("kb"), 0, 0, 4096)}


def ffmpeg_args(url: str, p: dict, start: float = 0, loop: bool = False, headers: str = "") -> list[str]:
    """ffmpeg, reading `url` and writing an AVI of JPEG frames and (if p["a"])
    32 kHz mono PCM to stdout, the picture fitted inside w x h keeping its
    shape, in multiples of 16. `headers` ("Name: value\r\n"...) go with an
    http(s) request."""
    args = ["ffmpeg", "-nostdin", "-loglevel", "error"]
    scheme = urlparse(url).scheme
    if scheme in ("http", "https"):
        args += ["-reconnect", "1", "-reconnect_streamed", "1", "-reconnect_delay_max", "5"]
        if headers:
            args += ["-headers", headers]
    elif scheme == "rtsp":
        args += ["-rtsp_transport", "tcp"]
    if start and start > 0:
        args += ["-ss", f"{start:g}"]
    if loop:
        args += ["-stream_loop", "-1"]
    args += ["-i", url, "-map", "0:v:0"]
    pix = "yuvj444p" if p["s"] == 444 else "yuvj420p"
    args += ["-vf", f"fps={p['fps']},scale={p['w']}:{p['h']}:force_original_aspect_ratio=decrease"
                    f":force_divisible_by=16,format={pix}",
             "-c:v", "mjpeg", "-q:v", str(p["q"])]
    if p["a"]:
        args += ["-map", "0:a:0?", "-c:a", "pcm_s16le", "-ar", str(AUDIO_RATE), "-ac", "1"]
    else:
        args += ["-an"]
    args += ["-map_metadata", "-1", "-f", "avi", "-"]
    return args


_REASONS = (
    (re.compile(r"Server returned (\d{3}[^\r\n(]*)"), lambda m: "the source said " + m.group(1).strip()),
    (re.compile(r"Connection refused|Connection timed out|Network is unreachable|Operation timed out"
                r"|No route to host|Failed to resolve|nodename nor servname|Name or service not known"),
     lambda m: "the hub can't reach the source"),
    (re.compile(r"Stream ends prematurely|partial file"),
     lambda m: "the source stopped sending (a server that can't send part of a file?)"),
    (re.compile(r"Invalid data found|does not contain any stream|Output file .* does not contain|"
                r"at least one of its streams received no packets"),
     lambda m: "the source isn't a video ffmpeg can read"),
)


def ffmpeg_reason(stderr: str) -> str:
    """A short reason, for a display's screen, from what ffmpeg printed when
    it could not convert a video."""
    for pattern, say in _REASONS:
        m = pattern.search(stderr or "")
        if m:
            return say(m)[:70]
    return "the hub could not convert the video"
