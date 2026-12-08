#!/usr/bin/env python3
"""Manage the Display Hub add-on on a Home Assistant OS / Supervised install,
from your own machine, with a long-lived access token. Short output, one line
per fact, so it is cheap to run from scripts (or by an agent).

    scripts/ha-addon.py status            installed and available versions, state
    scripts/ha-addon.py update            reload the store, update if newer, wait
                                          until it runs, show warnings from its log
    scripts/ha-addon.py restart
    scripts/ha-addon.py logs [-n 40] [--grep TEXT]
    scripts/ha-addon.py api GET /api/displays            the hub's own admin API,
    scripts/ha-addon.py api PUT /api/displays/ID --data layout.json
                                          through Home Assistant's login (ingress),
                                          so it works with lan_admin off

Where and how:
    --url    or HA_URL         default http://homeassistant.local:8123
    --token-file or HA_TOKEN_FILE, or HA_TOKEN   a long-lived access token
                               (your HA profile > Security); needs an admin user
    --slug                     default: the installed add-on whose slug ends
                               in _display_hub

Updates are made without a backup first (the add-on's data is only layouts
and firmware images); pass --backup to take one.

Needs Python 3.9+ and aiohttp (pip install aiohttp). Exit status 0 on success,
1 on failure, 2 if Home Assistant cannot be reached.
"""
from __future__ import annotations

import argparse
import asyncio
import json
import os
import sys
import time
from pathlib import Path

try:
    import aiohttp
except ImportError:
    sys.exit("needs aiohttp: pip install aiohttp")

SUFFIX = "_display_hub"


class HA:
    def __init__(self, url: str, token: str) -> None:
        self.url = url.rstrip("/")
        self.token = token
        self._id = 0

    async def __aenter__(self):
        self.session = aiohttp.ClientSession(timeout=aiohttp.ClientTimeout(total=None, connect=10))
        try:
            ws_url = self.url.replace("http", "ws", 1) + "/api/websocket"
            self.ws = await self.session.ws_connect(ws_url, heartbeat=30)
        except (aiohttp.ClientError, asyncio.TimeoutError, OSError) as err:
            await self.session.close()
            print(f"cannot reach {self.url}: {err.__class__.__name__} {err}".strip())
            sys.exit(2)
        await self.ws.receive_json()
        await self.ws.send_json({"type": "auth", "access_token": self.token})
        if (await self.ws.receive_json()).get("type") != "auth_ok":
            await self.session.close()
            sys.exit("token rejected")
        return self

    async def __aexit__(self, *exc):
        await self.ws.close()
        await self.session.close()

    async def sup(self, method: str, endpoint: str, data: dict | None = None):
        """Call the Supervisor's API through HA's WebSocket API."""
        self._id += 1
        msg = {"id": self._id, "type": "supervisor/api", "endpoint": endpoint, "method": method}
        if data is not None:
            msg["data"] = data
        if method == "post":
            msg["timeout"] = None           # updates take minutes
        await self.ws.send_json(msg)
        while True:
            r = await self.ws.receive_json()
            if r.get("id") == self._id:
                break
        if not r.get("success"):
            raise RuntimeError(f"{method} {endpoint}: {r.get('error', {}).get('message', r)}")
        return r.get("result")

    async def hub_api(self, slug: str, method: str, path: str, body: bytes | None = None):
        """Call the add-on's own HTTP API through HA's ingress proxy."""
        i = await self.sup("get", f"/addons/{slug}/info")
        session = (await self.sup("post", "/ingress/session"))["session"]
        url = f"{self.url}{i['ingress_url'].rstrip('/')}/{path.lstrip('/')}"
        headers = {"Content-Type": "application/json"} if body is not None else {}
        async with self.session.request(method, url, data=body, headers=headers,
                                        cookies={"ingress_session": session}) as r:
            return r.status, await r.text()

    async def logs(self, slug: str) -> str:
        async with self.session.get(f"{self.url}/api/hassio/addons/{slug}/logs",
                                    headers={"Authorization": f"Bearer {self.token}"}) as r:
            return await r.text() if r.status == 200 else ""


async def find_slug(ha: HA, slug: str | None) -> str:
    if slug:
        return slug
    for a in (await ha.sup("get", "/addons"))["addons"]:
        if a["slug"].endswith(SUFFIX):
            return a["slug"]
    sys.exit(f"no add-on ending in {SUFFIX} is installed")


async def info(ha: HA, slug: str) -> dict:
    return await ha.sup("get", f"/addons/{slug}/info")


def line(i: dict) -> str:
    v, latest = i.get("version"), i.get("version_latest")
    avail = f", {latest} available" if i.get("update_available") else ", up to date"
    return f"{i.get('slug')}: {v}{avail}, {i.get('state')}"


def problems(text: str, n: int = 15) -> list[str]:
    """Warning and error lines from the add-on's log, since it last started
    (the log keeps earlier runs too)."""
    lines = text.splitlines()
    starts = [i for i, ln in enumerate(lines) if "s6-rc: info: service legacy-services successfully started" in ln]
    if starts:
        lines = lines[starts[-1]:]
    out = [ln for ln in lines if " WARNING " in ln or " ERROR " in ln or "Traceback" in ln]
    return out[-n:]


async def wait_started(ha: HA, slug: str, seconds: int = 120) -> dict:
    end = time.time() + seconds
    while True:
        i = await info(ha, slug)
        if i.get("state") == "started" or time.time() > end:
            return i
        await asyncio.sleep(3)


async def main() -> int:
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    p.add_argument("command", choices=["status", "update", "restart", "logs", "api"])
    p.add_argument("args", nargs="*", help="api: METHOD PATH")
    p.add_argument("--data", help="api: a JSON file (or - for stdin) to send")
    p.add_argument("--url", default=os.environ.get("HA_URL", "http://homeassistant.local:8123"))
    p.add_argument("--token-file", default=os.environ.get("HA_TOKEN_FILE"))
    p.add_argument("--slug")
    p.add_argument("--backup", action="store_true", help="take a backup before updating")
    p.add_argument("-n", type=int, default=40, help="logs: how many lines")
    p.add_argument("--grep", help="logs: only lines containing this")
    a = p.parse_args()

    token = os.environ.get("HA_TOKEN")
    if a.token_file:
        token = Path(a.token_file).expanduser().read_text().strip()
    if not token:
        sys.exit("give a token: --token-file, HA_TOKEN_FILE or HA_TOKEN")

    async with HA(a.url, token) as ha:
        slug = await find_slug(ha, a.slug)
        if a.command == "status":
            print(line(await info(ha, slug)))
        elif a.command == "logs":
            lines = (await ha.logs(slug)).splitlines()
            if a.grep:
                lines = [ln for ln in lines if a.grep in ln]
            print("\n".join(lines[-a.n:]))
        elif a.command == "api":
            if len(a.args) != 2:
                sys.exit("api METHOD PATH")
            body = None
            if a.data:
                body = (sys.stdin.read() if a.data == "-" else Path(a.data).read_text()).encode()
            status, text = await ha.hub_api(slug, a.args[0].upper(), a.args[1], body)
            print(text if status < 400 else f"HTTP {status}: {text}")
            return 0 if status < 400 else 1
        elif a.command == "restart":
            await ha.sup("post", f"/addons/{slug}/restart")
            print(line(await wait_started(ha, slug)))
        elif a.command == "update":
            await ha.sup("post", "/store/reload")
            before = await info(ha, slug)
            if not before.get("update_available"):
                print(line(before))
                return 0
            old, new = before["version"], before["version_latest"]
            print(f"updating {slug} {old} -> {new}...", flush=True)
            await ha.sup("post", f"/store/addons/{slug}/update", {"backup": a.backup})
            after = await wait_started(ha, slug)
            print(line(after))
            if after.get("version") != new:
                print(f"update did not take: still {after.get('version')}")
                return 1
            await asyncio.sleep(5)              # let it start and log
            bad = problems(await ha.logs(slug))
            if bad:
                print("recent warnings/errors in its log:")
                print("\n".join(bad))
    return 0


if __name__ == "__main__":
    sys.exit(asyncio.run(main()))
