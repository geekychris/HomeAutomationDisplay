"""Run the hub:  python -m had_hub  (then open http://localhost:8390/).

Which house it talks to:

- As a Home Assistant add-on (SUPERVISOR_TOKEN is set): Home Assistant,
  through the Supervisor. Settings come from the add-on's options
  (/data/options.json) and the layouts are kept in /data.
- With HA_URL and HA_TOKEN (or --ha-url / --ha-token / --ha-token-file):
  that Home Assistant.
- Otherwise: the mock house, for trying things out.

--backend forces one or the other.
"""
from __future__ import annotations

import argparse
import asyncio
import ipaddress
import json
import logging
import os
import sys
from pathlib import Path

from aiohttp import web

from . import __version__
from .backends import HomeAssistantBackend, MockBackend
from .feeds import Feeds, WithFeeds, parse_symbols
from .firmware import Firmware
from .calendars import Calendars
from .todos import Todos
from .recent import Usage
from .messages import Messages
from .mqtt import MqttBridge, parse_url
from .registry import Registry
from .vault import Vault
from .server import Hub, advertise, lan_ip, make_app, unadvertise

log = logging.getLogger("had_hub")

ADDON_OPTIONS = Path("/data/options.json")
# Requests through HA's ingress come from the Supervisor at this address.
INGRESS_PROXY = "172.30.32.2"


def addon_options() -> dict:
    try:
        return json.loads(ADDON_OPTIONS.read_text())
    except (OSError, ValueError):
        return {}


def allow_from(networks: list[str]):
    """An admin_allowed check for the given addresses / CIDR ranges."""
    nets = [ipaddress.ip_network(n.strip(), strict=False) for n in networks if n.strip()]

    def allowed(remote: str | None) -> bool:
        try:
            ip = ipaddress.ip_address(remote or "")
        except ValueError:
            return False
        return any(ip in n for n in nets)
    return allowed


def main(argv: list[str] | None = None) -> None:
    p = argparse.ArgumentParser(prog="had_hub", description="Hub for Cheap Yellow Display panels")
    p.add_argument("--host", default="0.0.0.0")
    p.add_argument("--port", type=int, default=int(os.environ.get("HUB_PORT", 8390)))
    p.add_argument("--config", default=None,
                   help="where display layouts are kept (default: hub-data/displays.json, "
                        "or /data/displays.json as an add-on)")
    p.add_argument("--backend", choices=["auto", "mock", "homeassistant"], default="auto")
    p.add_argument("--ha-url", default=os.environ.get("HA_URL"),
                   help="Home Assistant, e.g. http://homeassistant.local:8123 (env HA_URL)")
    p.add_argument("--ha-token", default=os.environ.get("HA_TOKEN"),
                   help="a long-lived access token (env HA_TOKEN)")
    p.add_argument("--ha-token-file", default=os.environ.get("HA_TOKEN_FILE"),
                   help="read the token from this file instead")
    p.add_argument("--no-verify-ssl", action="store_true", help="accept HA's self-signed certificate")
    p.add_argument("--admin-from", default=os.environ.get("HUB_ADMIN_FROM"),
                   help="comma-separated addresses/CIDRs allowed to use the admin page (default: anyone)")
    p.add_argument("--tick", type=float, default=3.0, help="mock: seconds between simulation steps")
    p.add_argument("--no-mdns", action="store_true", help="do not advertise the hub on the LAN")
    p.add_argument("--advertise-ip", default=os.environ.get("HUB_ADVERTISE_IP"),
                   help="address to advertise (default: this machine's LAN address)")
    p.add_argument("--firmware-dir", default=os.environ.get("HUB_FIRMWARE_DIR"),
                   help="where firmware images for over-the-air updates are kept "
                        "(default: 'firmware' beside the layouts)")
    p.add_argument("--auto-update", action="store_true", default=None,
                   help="install newer firmware on displays as soon as they connect")
    p.add_argument("--no-firmware-download", action="store_true",
                   help="do not fetch this version's firmware from GitHub at start")
    p.add_argument("--stocks", default=os.environ.get("HUB_STOCKS"),
                   help="ticker symbols to make stock.* entities for, e.g. INTU,NVDA")
    p.add_argument("--currencies", default=os.environ.get("HUB_CURRENCIES"),
                   help="currency pairs to make fx.* entities for, e.g. USD/MXN,EUR/USD")
    p.add_argument("--radio", default=os.environ.get("HUB_RADIO"),
                   help="radio stations for displays with a speaker: 'Name=URL,Name=URL'")
    p.add_argument("--mqtt", default=os.environ.get("HUB_MQTT"),
                   help="an MQTT broker for messages and HA discovery: mqtt://user:pass@host:1883 "
                        "(an add-on finds Mosquitto by itself)")
    p.add_argument("--no-mqtt", action="store_true", help="do not use MQTT")
    p.add_argument("--video-vault", default=os.environ.get("HUB_VIDEO_VAULT_URL"),
                   help="a video vault (github.com/geekychris/video-vault) whose videos join the library")
    p.add_argument("--video-vault-token", default=os.environ.get("HUB_VIDEO_VAULT_TOKEN"),
                   help="the vault's API token (or HUB_VIDEO_VAULT_TOKEN)")
    p.add_argument("-v", "--verbose", action="store_true")
    p.add_argument("--version", action="version", version=f"had_hub {__version__}")
    args = p.parse_args(argv)

    supervisor_token = os.environ.get("SUPERVISOR_TOKEN")
    opts = addon_options() if supervisor_token else {}
    level = logging.DEBUG if args.verbose else getattr(logging, str(opts.get("log_level", "info")).upper(), logging.INFO)
    logging.basicConfig(level=level, format="%(asctime)s %(levelname)s %(name)s: %(message)s")
    if level > logging.DEBUG:
        logging.getLogger("aiohttp.access").setLevel(logging.WARNING)

    token = args.ha_token
    if not token and args.ha_token_file:
        token = Path(args.ha_token_file).read_text().strip()
    kind = args.backend
    if kind == "auto":
        kind = "homeassistant" if (supervisor_token or (args.ha_url and token)) else "mock"

    admin_allowed = allow_from(args.admin_from.split(",")) if args.admin_from else None
    if kind == "mock":
        backend = MockBackend(tick=args.tick)
        config = args.config or "hub-data/displays.json"
    elif supervisor_token and not args.ha_url:
        backend = HomeAssistantBackend.from_supervisor(supervisor_token)
        config = args.config or "/data/displays.json"
        if not opts.get("lan_admin", False):
            admin_allowed = allow_from([INGRESS_PROXY] + (args.admin_from or "").split(","))
        if opts.get("advertise_ip"):
            args.advertise_ip = opts["advertise_ip"]
        if opts.get("mdns") is False:
            args.no_mdns = True
    else:
        if not args.ha_url or not token:
            sys.exit("had_hub: the homeassistant backend needs --ha-url and a token "
                     "(--ha-token, --ha-token-file, or HA_URL / HA_TOKEN)")
        backend = HomeAssistantBackend(args.ha_url, token, verify_ssl=not args.no_verify_ssl)
        config = args.config or "hub-data/displays.json"

    # Stock prices and exchange rates as entities of the hub's own (feeds.py).
    symbols = parse_symbols(args.stocks if args.stocks is not None else opts.get("stocks"),
                            args.currencies if args.currencies is not None else opts.get("currencies"))
    # Always wrapped: the calculator tile is one of the hub's own entities too.
    backend = WithFeeds(backend, Feeds(symbols))
    if symbols:
        logging.getLogger(__name__).info("quotes for %s", ", ".join(symbols))

    # Firmware for over-the-air updates, beside the layouts (/data/firmware
    # as an add-on). As an add-on, the options decide; otherwise the flags.
    firmware = Firmware(Path(args.firmware_dir) if args.firmware_dir else Path(config).parent / "firmware")
    auto_update = bool(opts.get("auto_update", False)) if args.auto_update is None else True
    fetch = bool(opts.get("firmware_download", True)) and not args.no_firmware_download
    if args.radio:
        radio = [{"name": n.strip(), "url": u.strip()} for n, _, u in
                 (x.partition("=") for x in args.radio.split(",") if "=" in x)]
    else:
        radio = [r for r in opts.get("radio", []) if isinstance(r, dict)]
    # Messages (messages.py), and MQTT to send them and to appear in Home
    # Assistant (mqtt.py): as an add-on, the Mosquitto add-on's broker.
    bridge = None
    mqtt_url = args.mqtt or opts.get("mqtt_url") or None
    if not args.no_mqtt and opts.get("mqtt", True) is not False and (mqtt_url or supervisor_token):
        try:
            broker = parse_url(mqtt_url) if mqtt_url else None
        except ValueError as err:
            sys.exit(f"had_hub: {err}")
        bridge = MqttBridge(broker, supervisor_token=supervisor_token, version=__version__)
    # A video vault: its videos join the library, converted ahead of time (vault.py).
    vault_url = args.video_vault or opts.get("video_vault_url") or ""
    vault = None
    if vault_url:
        vault = Vault(vault_url, args.video_vault_token or opts.get("video_vault_token") or "")
        logging.getLogger(__name__).info("video vault %s", vault.url)
    hub = Hub(backend, Registry(config), admin_allowed=admin_allowed,
              firmware=firmware, auto_update=auto_update, fetch_firmware=fetch, radio=radio,
              messages=Messages(Path(config).parent / "messages.json"), mqtt=bridge,
              calendars=Calendars(Path(config).parent / "calendars.json"),
              todos=Todos(Path(config).parent / "todos.json"), vault=vault,
              recent=Usage(Path(config).parent / "recent.json"))
    app = make_app(hub)

    async def run() -> None:
        runner = web.AppRunner(app)
        await runner.setup()
        await web.TCPSite(runner, args.host, args.port).start()
        handle = None if args.no_mdns else await advertise(args.port, args.advertise_ip)
        log.info("hub %s up (%s backend, layouts in %s): admin page http://localhost:%d/, "
                 "displays connect to ws://%s:%d/ws", __version__, backend.name, config, args.port,
                 args.advertise_ip or lan_ip(), args.port)
        try:
            await asyncio.Event().wait()
        finally:
            await unadvertise(handle)
            await runner.cleanup()

    try:
        asyncio.run(run())
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
