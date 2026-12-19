"""The video vault (github.com/geekychris/video-vault): a service that keeps
videos and converts each, ahead of time, into a copy for every kind of
display. With one configured (video_vault_url and video_vault_token), the
hub lists its ready videos beside its own library (video.vault_<id>) and,
to play one, asks the vault for the copy that fits the display instead of
converting it live. docs/video.md.
"""
from __future__ import annotations

import logging
import re
from urllib.parse import quote

import aiohttp

log = logging.getLogger(__name__)

PREFIX = "vault_"
_NOT_ID = re.compile(r"[^a-z0-9_]+")


class VaultError(Exception):
    """The vault couldn't be reached, or said no."""


def library_entry(v: dict) -> dict | None:
    """A vault video as a hub library entry: id vault_<id> (an entity id's
    characters), its name, and where it lives."""
    vid = str(v.get("id") or "")
    if not vid or not v.get("name"):
        return None
    return {"id": PREFIX + _NOT_ID.sub("_", vid.lower()).strip("_"), "name": str(v["name"])[:47],
            "about": str(v.get("about") or "")[:200], "url": f"vault:{vid}", "vault": vid,
            "duration": v.get("duration")}


class Vault:
    """A client for one vault."""

    def __init__(self, url: str, token: str) -> None:
        self.url = url.rstrip("/")
        self.token = token
        self.headers = {"Authorization": f"Bearer {token}"} if token else {}
        self._session: aiohttp.ClientSession | None = None

    def session(self) -> aiohttp.ClientSession:
        if self._session is None or self._session.closed:
            self._session = aiohttp.ClientSession(headers=self.headers,
                                                  timeout=aiohttp.ClientTimeout(total=None, connect=10, sock_read=30))
        return self._session

    async def close(self) -> None:
        if self._session and not self._session.closed:
            await self._session.close()

    def video_url(self, vid: str, tail: str = "") -> str:
        return f"{self.url}/api/v1/videos/{quote(vid, safe='')}{tail}"

    async def ready(self) -> list[dict]:
        """The vault's ready videos, as library entries."""
        try:
            async with self.session().get(f"{self.url}/api/v1/videos", params={"ready": "1"},
                                          timeout=aiohttp.ClientTimeout(total=20)) as r:
                if r.status != 200:
                    raise VaultError(f"the vault said {r.status} {r.reason}")
                data = await r.json()
        except (aiohttp.ClientError, TimeoutError) as err:
            raise VaultError(f"the vault can't be reached: {err}") from None
        out = []
        for v in data.get("videos") or []:
            e = library_entry(v) if isinstance(v, dict) else None
            if e:
                out.append(e)
        return out

    def fit_params(self, p: dict, kb: int) -> dict:
        """The display, as the vault's fit endpoint takes it."""
        q = {"w": p["w"], "h": p["h"], "fps": p["fps"], "s": p["s"], "a": p["a"]}
        if kb:
            q["kb"] = kb
        return q

    def source_url(self, vid: str) -> str:
        """The kept original, for converting live when no copy fits."""
        return self.video_url(vid, "/source")

    def ffmpeg_headers(self) -> str:
        return "".join(f"{k}: {v}\r\n" for k, v in self.headers.items())
