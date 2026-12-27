"""Firmware images for over-the-air updates.

The hub keeps one app image per board (the newest it has) in a folder of its
own, and offers it to displays of that board running an older version. A
display downloads it from GET /fw/<file> on the hub, checks it and restarts
into it (components/hub/ota.c; the messages are in docs/protocol.md).

Images come from two places:
- the GitHub release matching the hub's own version, fetched at start
  (home-automation-display-<version>-<board>-app.bin), and
- uploads on the admin page, for builds of your own.

An image says which board it is for in its own bytes ("HADBOARD:<id>", from
boards.c), and which version it is in its app description, so the file name
does not matter and an image for one board is never offered to another.
"""
from __future__ import annotations

import hashlib
import logging
import os
import re
import struct
import tempfile
from dataclasses import dataclass
from pathlib import Path

log = logging.getLogger(__name__)

IMAGE_MAGIC = 0xE9
APP_DESC_MAGIC = 0xABCD5432
APP_DESC_AT = 32                # after the image header (24) and the first segment's header (8)
BOARD_TAG = re.compile(rb"HADBOARD:([a-z0-9_]{1,32})\x00")
MAX_IMAGE = 8 * 1024 * 1024     # the P4's slot is 7 MB, the small boards' 1.875 MB
RELEASE_URL = ("https://github.com/geekychris/HomeAutomationDisplay/releases/download/"
               "v{version}/home-automation-display-{version}-{env}-app.bin")
# The build names (PlatformIO environments, as in the release file names).
RELEASE_ENVS = ("cyd", "st7796r", "sunton35c", "crowpanel_p4_9", "crowpanel_s3_7")


class FirmwareError(ValueError):
    pass


@dataclass(frozen=True)
class Image:
    board: str
    version: str
    path: Path
    sha256: str
    size: int

    def json(self) -> dict:
        return {"board": self.board, "version": self.version, "file": self.path.name,
                "size": self.size, "sha256": self.sha256}


def parse(data: bytes) -> tuple[str, str]:
    """(board, version) of an app image, or FirmwareError saying why not."""
    if len(data) < 256 or data[0] != IMAGE_MAGIC:
        if any(len(data) > at and data[at] == IMAGE_MAGIC for at in (0x1000, 0x2000)):
            raise FirmwareError("this is the merged image for USB flashing: upload the -app.bin one")
        raise FirmwareError("not an ESP32 firmware image")
    if struct.unpack_from("<I", data, APP_DESC_AT)[0] != APP_DESC_MAGIC:
        raise FirmwareError("no app description: upload the app image (…-app.bin, or "
                            "home_automation_display.bin from the build), not the merged one")
    version = data[APP_DESC_AT + 16:APP_DESC_AT + 48].split(b"\0")[0].decode("ascii", "replace")
    m = BOARD_TAG.search(data)
    if not m:
        raise FirmwareError("no board tag: firmware before 0.7.0 cannot be installed over the air")
    return m.group(1).decode(), version


def version_key(v: str | None) -> tuple[int, ...]:
    """0.6.1 -> (0, 6, 1). Anything after - or + (a build of your own, -dirty)
    is ignored; a version with no numbers sorts below everything."""
    if not v:
        return ()
    core = re.split(r"[-+ ]", v.strip().lstrip("v"), maxsplit=1)[0]
    parts = core.split(".")
    if not all(p.isdigit() for p in parts):
        return ()
    return tuple(int(p) for p in parts)


def newer(a: str | None, b: str | None) -> bool:
    """Is version a newer than version b?"""
    ka, kb = version_key(a), version_key(b)
    return bool(ka) and ka > kb


class Firmware:
    def __init__(self, folder: Path) -> None:
        self.folder = Path(folder)
        self.images: dict[str, Image] = {}       # board -> the newest image for it
        self.scan()

    def scan(self) -> None:
        images: dict[str, Image] = {}
        if self.folder.is_dir():
            for f in sorted(self.folder.glob("*.bin")):
                try:
                    data = f.read_bytes()
                    board, version = parse(data)
                except (OSError, FirmwareError) as err:
                    log.warning("firmware %s: %s", f.name, err)
                    continue
                img = Image(board, version, f, hashlib.sha256(data).hexdigest(), len(data))
                old = images.get(board)
                if not old or newer(version, old.version):
                    images[board] = img
        self.images = images

    def add(self, data: bytes) -> Image:
        """Keep an uploaded or downloaded image. Older images of its board
        are removed; it replaces one of the same version."""
        if len(data) > MAX_IMAGE:
            raise FirmwareError("image too big")
        board, version = parse(data)
        name = f"{board}-{re.sub(r'[^0-9A-Za-z.+_-]', '_', version)[:32] or 'unknown'}.bin"
        self.folder.mkdir(parents=True, exist_ok=True)
        fd, tmp = tempfile.mkstemp(dir=self.folder, suffix=".part")
        with os.fdopen(fd, "wb") as fh:
            fh.write(data)
        os.replace(tmp, self.folder / name)
        for f in self.folder.glob(f"{board}-*.bin"):
            if f.name != name:
                f.unlink(missing_ok=True)
        self.scan()
        log.info("firmware %s for %s", version, board)
        return self.images[board]

    def path(self, name: str) -> Path | None:
        """The file to serve for GET /fw/<name>: only an image we hold, by
        its exact name (whatever it is called in the folder)."""
        for img in self.images.values():
            if img.path.name == name:
                return img.path
        return None

    def offer(self, hello: dict, force: bool = False) -> Image | None:
        """The image to offer a display, or None: it must take updates, an
        image for its board must be newer than what it runs (unless forced:
        reinstalling, e.g. a rebuilt image of the same version), and it must
        not be a version that already failed there (rolled back)."""
        if not hello.get("ota"):
            return None
        img = self.images.get(hello.get("board") or "")
        if not img or not (force or newer(img.version, hello.get("fw"))):
            return None
        if hello.get("rb") == img.version:
            return None
        return img

    def json(self) -> list[dict]:
        return [img.json() for _, img in sorted(self.images.items())]

    async def fetch_release(self, version: str, session) -> int:
        """Download the release images for `version` that we do not have yet.
        Returns how many were added. Network trouble is logged, not raised."""
        added = 0
        for env in RELEASE_ENVS:
            url = RELEASE_URL.format(version=version, env=env)
            try:
                async with session.get(url) as r:
                    if r.status == 404:
                        log.debug("no release image %s", url)
                        continue
                    if r.status != 200:
                        log.warning("firmware download %s: HTTP %s", url, r.status)
                        continue
                    data = await r.read()
                board, v = parse(data)
                have = self.images.get(board)
                if have and not newer(v, have.version):
                    continue                    # the same, or an upload newer than the release
                self.add(data)
                added += 1
            except FirmwareError as err:
                log.warning("firmware download %s: %s", url, err)
            except Exception as err:            # offline, DNS, TLS: try again next start
                log.warning("firmware download %s failed: %s", url, err)
                break
        return added
