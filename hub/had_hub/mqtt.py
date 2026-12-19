"""The hub on MQTT: messages in, acknowledgements out, and Home Assistant
entities by MQTT discovery.

In (anyone may publish):
    had/message             a message for every display: JSON, or plain text
                            ("warning: garage open" sets the severity)
    had/message/<display>   for one display (its id or name)
    had/ack                 acknowledge: a message id, or "all"
    had/clear               remove: a message id, "acked" or "all"
    had/todo/<list>         a to-do list from outside Home Assistant: JSON
                            (docs/todo-service.md), retained; empty removes it.
                            Ticks on displays go out on had/todo/<list>/event.
    had/video               play a video on every display that plays video: a
                            library video's name or id, a URL, or JSON as for
                            POST /api/video; "stop" stops it
    had/video/<display>     the same, on one display (its id or name)
    had/calendar/<name>     a calendar from outside Home Assistant: JSON, a list
                            of events or {"name", "events"} (retained is fine:
                            it is the calendar as it is now); an empty payload
                            removes it

Out:
    had/status                  online / offline (retained; the will)
    had/message/<id>/ack        when someone acknowledges: JSON with who
    had/messages/state          {"unacked", "count", "latest"} (retained)

Discovery (retained, under homeassistant/): a "Display Hub" device with a
notify entity for all displays and one for each display, a sensor counting
unacknowledged messages, and an "Acknowledge all" button. So Home Assistant's
own notify.send_message reaches the displays.

As an add-on the broker comes from the Supervisor (the Mosquitto add-on's
login, `services: mqtt:want`); otherwise from --mqtt mqtt://user:pass@host:1883.
"""
from __future__ import annotations

import asyncio
import json
import logging
import os
from urllib.parse import unquote, urlparse

from .messages import parse_payload
from .registry import ConfigError

log = logging.getLogger(__name__)

PREFIX = "had"
DISCOVERY = "homeassistant"
NODE = "had_hub"


def parse_url(url: str) -> dict:
    """mqtt://user:pass@host:1883 -> broker settings."""
    u = urlparse(url if "://" in url else f"mqtt://{url}")
    if u.scheme not in ("mqtt", "mqtts") or not u.hostname:
        raise ValueError("the MQTT broker is mqtt://[user:password@]host[:port]")
    return {"host": u.hostname, "port": u.port or (8883 if u.scheme == "mqtts" else 1883),
            "username": unquote(u.username) if u.username else None,
            "password": unquote(u.password) if u.password else None, "ssl": u.scheme == "mqtts"}


async def supervisor_broker(token: str) -> dict | None:
    """The broker Home Assistant's Supervisor offers add-ons (Mosquitto)."""
    import aiohttp
    try:
        async with aiohttp.ClientSession(timeout=aiohttp.ClientTimeout(total=10)) as s:
            async with s.get("http://supervisor/services/mqtt",
                             headers={"Authorization": f"Bearer {token}"}) as r:
                if r.status != 200:
                    return None
                d = (await r.json()).get("data") or {}
    except Exception as err:
        log.debug("supervisor mqtt service: %s", err)
        return None
    if not d.get("host"):
        return None
    return {"host": d["host"], "port": int(d.get("port") or 1883), "username": d.get("username"),
            "password": d.get("password"), "ssl": bool(d.get("ssl"))}


def video_payload(text: str) -> dict:
    """had/video's payload: JSON as for POST /api/video, "stop", a URL, or a
    library video's name or id."""
    if text.startswith("{"):
        try:
            data = json.loads(text)
        except ValueError:
            raise ConfigError("had/video: not valid JSON") from None
        if not isinstance(data, dict):
            raise ConfigError("had/video: JSON must be an object")
        return data
    if text.casefold() == "stop":
        return {"stop": True}
    if "://" in text:
        return {"url": text}
    return {"video": text}


def slug(s: str) -> str:
    return "".join(c if c.isalnum() else "_" for c in s.lower()).strip("_") or "display"


class MqttBridge:
    def __init__(self, broker: dict | None = None, supervisor_token: str | None = None,
                 version: str = "", prefix: str = PREFIX, discovery: str = DISCOVERY) -> None:
        self.broker = broker
        self.supervisor_token = supervisor_token
        self.version = version
        self.prefix = prefix
        self.discovery = discovery
        self.hub = None                 # set by Hub
        self.status = "not started"
        self._client = None
        self._task: asyncio.Task | None = None
        self._announced: set[str] = set()     # display ids with a notify entity

    # ------------------------------------------------------------ running

    def start(self) -> None:
        if not self._task:
            self._task = asyncio.create_task(self._run())

    async def stop(self) -> None:
        if self._task:
            self._task.cancel()
            self._task = None

    async def _find_broker(self) -> dict | None:
        if self.broker:
            return self.broker
        if self.supervisor_token:
            return await supervisor_broker(self.supervisor_token)
        return None

    async def _run(self) -> None:
        try:
            import aiomqtt
        except ImportError:
            self.status = "off (aiomqtt is not installed)"
            log.warning("MQTT: %s", self.status)
            return
        wait = 5
        said_no_broker = False
        while True:
            cfg = await self._find_broker()
            if not cfg:
                self.status = "no MQTT broker (install the Mosquitto add-on, or give --mqtt)"
                if not said_no_broker:
                    log.info("MQTT: %s; trying again every 5 minutes", self.status)
                    said_no_broker = True
                await asyncio.sleep(300)
                continue
            where = f"{cfg['host']}:{cfg['port']}"
            try:
                tls = None
                if cfg.get("ssl"):
                    import ssl
                    tls = ssl.create_default_context()
                will = aiomqtt.Will(f"{self.prefix}/status", "offline", qos=1, retain=True)
                async with aiomqtt.Client(cfg["host"], cfg["port"], username=cfg.get("username"),
                                          password=cfg.get("password"), identifier=f"{NODE}-{os.getpid()}",
                                          will=will, tls_context=tls, keepalive=30) as client:
                    self._client = client
                    self._announced.clear()
                    self.status = f"connected to {where}"
                    log.info("MQTT: %s", self.status)
                    wait = 5
                    await client.publish(f"{self.prefix}/status", "online", qos=1, retain=True)
                    for t in ("message", "message/+", "ack", "clear", "calendar/+", "todo/+"):
                        await client.subscribe(f"{self.prefix}/{t}", qos=1)
                    await self.announce()
                    self.publish_state()
                    async for msg in client.messages:
                        await self.handle(str(msg.topic), msg.payload, retained=msg.retain)
            except asyncio.CancelledError:
                raise
            except Exception as err:          # MqttError, refused login, DNS
                self.status = f"cannot reach {where}: {err}"
                log.warning("MQTT: %s (again in %ds)", self.status, wait)
            finally:
                self._client = None
            await asyncio.sleep(wait)
            wait = min(wait * 2, 300)

    # ------------------------------------------------------------ in

    async def handle(self, topic: str, payload, retained: bool = False) -> None:
        """One message from the broker. A retained one on had/message would
        be sent again at every start, so those are ignored."""
        hub = self.hub
        if hub is None:
            return
        parts = topic.split("/")
        if parts[0] != self.prefix or len(parts) < 2:
            return
        text = payload.decode("utf-8", "replace").strip() if isinstance(payload, (bytes, bytearray)) else str(payload or "").strip()
        try:
            if parts[1] == "message" and len(parts) in (2, 3):
                if retained:
                    log.info("MQTT: ignored a retained message on %s (publish without retain)", topic)
                    return
                data = parse_payload(text)
                if len(parts) == 3:
                    data["displays"] = [parts[2]]
                data.setdefault("source", "mqtt")
                await hub.post_message(data, source="mqtt")
            elif parts[1] == "video" and len(parts) in (2, 3):
                if retained:
                    log.info("MQTT: ignored a retained message on %s (publish without retain)", topic)
                    return
                data = video_payload(text)
                if len(parts) == 3:
                    data["display"] = parts[2]
                if data.get("stop"):
                    hub.video_stop(data)
                else:
                    hub.video(data)
            elif parts[1] == "ack" and len(parts) == 2 and not retained:
                hub.ack_message(text or "all", by="mqtt")
            elif parts[1] == "clear" and len(parts) == 2 and not retained:
                hub.clear_messages(text or "acked")
            elif parts[1] == "calendar" and len(parts) == 3:
                if not text:
                    hub.calendars.remove_pushed("calendar.had_" + parts[2])
                    hub.backend.feeds.drop_state("calendar.had_" + parts[2])
                    return
                try:
                    data = json.loads(text)
                except ValueError:
                    raise ConfigError("a calendar is JSON") from None
                eid = hub.pushed_calendar(parts[2], data)
                log.info("MQTT: calendar %s, %d events", eid, len(hub.calendars.pushed[eid]["events"]))
            elif parts[1] == "todo" and len(parts) == 3:
                from .todos import PUSHED, list_key
                if not text:
                    eid = PUSHED + list_key(parts[2])
                    hub.todos.remove_pushed(eid)
                    hub.backend.feeds.drop_state(eid)
                    return
                try:
                    data = json.loads(text)
                except ValueError:
                    raise ConfigError("a to-do list is JSON") from None
                eid = hub.pushed_todo(parts[2], data)
                log.info("MQTT: to-do list %s, %d items", eid, len(hub.todos.pushed[eid]["items"]))
        except ConfigError as err:
            log.warning("MQTT %s: %s", topic, err)

    # ------------------------------------------------------------ out

    def publish(self, topic: str, payload, retain: bool = False) -> None:
        if not self._client:
            return
        if not isinstance(payload, (str, bytes)):
            payload = json.dumps(payload, ensure_ascii=False)

        async def send():
            try:
                await self._client.publish(topic, payload, qos=1, retain=retain)
            except Exception as err:
                log.debug("MQTT publish %s: %s", topic, err)
        asyncio.ensure_future(send())

    def publish_ack(self, m: dict) -> None:
        self.publish(f"{self.prefix}/message/{m['id']}/ack",
                     {"id": m["id"], "title": m["title"], "text": m["text"], "severity": m["severity"],
                      "by": m["acked_by"], "ts": m["acked"]})

    def publish_state(self) -> None:
        if not self.hub:
            return
        ms = self.hub.messages
        latest = ms.all()[:1]
        self.publish(f"{self.prefix}/messages/state",
                     {"unacked": len(ms.unacked()), "count": len(ms.items),
                      "latest": (latest[0]["title"] or latest[0]["text"]) if latest else ""}, retain=True)

    def _device(self) -> dict:
        return {"identifiers": [NODE], "name": "Display Hub", "manufacturer": "HomeAutomationDisplay",
                "model": "Display Hub", "sw_version": self.version}

    def _config(self, component: str, object_id: str, cfg: dict) -> None:
        cfg = {"unique_id": f"{NODE}_{object_id}",
               "availability_topic": f"{self.prefix}/status", "device": self._device(), **cfg}
        self.publish(f"{self.discovery}/{component}/{NODE}/{object_id}/config", cfg, retain=True)

    async def announce(self) -> None:
        """Discovery for the hub's entities and each display's notify entity
        (again for displays added since)."""
        if not self._client or not self.hub:
            return
        if not self._announced:
            self._config("notify", "message", {"name": "Message to all displays",
                                               "command_topic": f"{self.prefix}/message",
                                               "icon": "mdi:message-alert"})
            self._config("sensor", "unacked", {"name": "Unacknowledged messages",
                                               "state_topic": f"{self.prefix}/messages/state",
                                               "value_template": "{{ value_json.unacked }}",
                                               "json_attributes_topic": f"{self.prefix}/messages/state",
                                               "icon": "mdi:message-badge", "state_class": "measurement"})
            self._config("button", "ack_all", {"name": "Acknowledge all messages",
                                               "command_topic": f"{self.prefix}/ack", "payload_press": "all",
                                               "icon": "mdi:check-all"})
        for display_id, name in self.hub.display_names().items():
            if display_id in self._announced:
                continue
            self._announced.add(display_id)
            self._config("notify", f"message_{slug(display_id)}",
                         {"name": f"Message to {name}", "command_topic": f"{self.prefix}/message/{display_id}",
                          "icon": "mdi:message-text"})
        self._announced.add("")
