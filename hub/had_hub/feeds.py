"""Entities the hub makes itself: stock prices, exchange rates and tools.

They sit beside Home Assistant's entities, so the admin page lists them and
any tile can show them: a plain tile (price, and the day's change in green
or red), a graph (the price over the last day or week) or a gauge.

    stock.intu      Intuit, in USD
    fx.usd_mxn      how many Mexican pesos a US dollar buys
    tool.calculator a calculator tile, which opens on the display (firmware 0.8.0)
    tool.speaker    volume, test sounds and the radio (displays with a speaker)
    tool.clock      timers, alarms and a stopwatch
    tool.messages   the messages list, with severities (firmware 0.9.0)
    tool.signs      the signs on now (show, hide here, end) and quick starts (0.10.1)
    video.<id>      a video from the hub's library (videos.py): a tile that plays it (0.13.0)

The symbols come from the add-on's options (`stocks`, `currencies`) or the
command line. Prices come from Yahoo Finance's chart API, which needs no
key. It is unofficial and the prices are delayed (about 15 minutes for
stocks), which is fine on a wall panel but not for trading.
"""
from __future__ import annotations

import asyncio
import logging
import re
import time

from .backends.base import Backend
from .entities import EntityState

log = logging.getLogger(__name__)

CHART_URL = "https://query1.finance.yahoo.com/v8/finance/chart/{symbol}"
HEADERS = {"User-Agent": "Mozilla/5.0 (had_hub)"}
POLL_S = 5 * 60
FEED_DOMAINS = {"stock", "fx", "tool", "video"}
# Always there: tiles that open something on the display rather than act.
TOOLS = {"tool.calculator": "Calculator", "tool.speaker": "Speaker", "tool.clock": "Clock",
         "tool.messages": "Messages", "tool.signs": "Signs"}
STOCK = re.compile(r"^[A-Z0-9.\-^]{1,12}$")
CURRENCY = re.compile(r"^([A-Z]{3})[/ _-]?([A-Z]{3})$")


def feed_domain(entity_id: str) -> bool:
    """The hub's own entities: quotes, tools, videos, pushed calendars and to-do lists."""
    return (entity_id.split(".", 1)[0] in FEED_DOMAINS or entity_id.startswith("calendar.had_")
            or entity_id.startswith("todo.had_"))


def parse_symbols(stocks: list[str] | str | None, currencies: list[str] | str | None) -> dict[str, str]:
    """entity_id -> Yahoo symbol. Bad entries are logged and skipped."""
    def items(v):
        if not v:
            return []
        if isinstance(v, str):
            v = re.split(r"[,\s]+", v)
        return [str(x).strip().upper() for x in v if str(x).strip()]
    out: dict[str, str] = {}
    for s in items(stocks):
        if STOCK.match(s):
            out[f"stock.{re.sub(r'[^a-z0-9]', '_', s.lower())}"] = s
        else:
            log.warning("stocks: %r is not a ticker symbol", s)
    for c in items(currencies):
        m = CURRENCY.match(c)
        if not m:
            log.warning("currencies: %r is not a pair like USD/MXN", c)
            continue
        base, quote = m.groups()
        out[f"fx.{base.lower()}_{quote.lower()}"] = f"{quote}=X" if base == "USD" else f"{base}{quote}=X"
    return out


def entity_from_chart(entity_id: str, symbol: str, result: dict) -> tuple[EntityState, list[tuple[float, float]]]:
    """The entity, and its (time, price) points, from one chart response."""
    meta = result.get("meta", {})
    price = meta.get("regularMarketPrice")
    ts = result.get("timestamp") or []
    closes = ((result.get("indicators") or {}).get("quote") or [{}])[0].get("close") or []
    points = [(float(t), float(c)) for t, c in zip(ts, closes) if c is not None]
    if price is None and points:
        price = points[-1][1]
    prev = previous_close(meta, points)
    fx = entity_id.startswith("fx.")
    if fx:
        base, quote = entity_id[3:].upper().split("_")
        name, unit = f"{base} to {quote}", quote
    else:
        name = f"{meta.get('shortName') or meta.get('longName') or symbol} ({symbol})"
        unit = meta.get("currency") or ""
    attrs = {"friendly_name": name, "unit_of_measurement": unit,
             "suggested_display_precision": 3 if fx else 2, "symbol": symbol}
    if price is not None and prev:
        attrs["change"] = round(price - prev, 4)
        attrs["change_pct"] = round((price - prev) / prev * 100, 2)
        attrs["previous_close"] = prev
    if meta.get("regularMarketTime"):
        attrs["as_of"] = meta["regularMarketTime"]
    state = str(price) if price is not None else "unavailable"
    return EntityState(entity_id, state, attrs), points


def previous_close(meta: dict, points: list[tuple[float, float]]) -> float | None:
    """The close of the trading day before the latest one: Yahoo's own
    (official, after the closing auction) when the chart is of one day.
    Over several days chartPreviousClose is the close before the whole
    range, so then take the last price of the day before, in the exchange's
    time zone."""
    if meta.get("previousClose"):
        return meta["previousClose"]
    if points:
        off = meta.get("gmtoffset") or 0
        day = lambda t: int((t + off) // 86400)
        last = day(points[-1][0])
        before = [c for t, c in points if day(t) < last]
        if before:
            return before[-1]
    return meta.get("chartPreviousClose")


class Feeds:
    def __init__(self, symbols: dict[str, str], session_factory=None, poll_s: int = POLL_S) -> None:
        self.symbols = symbols
        self.states: dict[str, EntityState] = {}
        self.points: dict[str, list[tuple[float, float]]] = {}      # the last session, for graphs
        self._spans: dict[tuple, tuple[float, list[tuple[float, float]]]] = {}   # longer graphs
        self._listeners = []
        self._session_factory = session_factory
        self._poll_s = poll_s
        self._task: asyncio.Task | None = None
        self.error = ""
        for entity_id, symbol in symbols.items():     # listed at once, filled in by the first poll
            self.states[entity_id] = EntityState(entity_id, "unavailable",
                                                 {"friendly_name": symbol, "symbol": symbol})
        for entity_id, name in TOOLS.items():
            self.states[entity_id] = EntityState(entity_id, "on", {"friendly_name": name})

    def put_state(self, e: EntityState, notify: bool = True) -> None:
        """An entity of the hub's own (a pushed calendar), new or changed."""
        self.states[e.entity_id] = e
        for listener in self._listeners if notify else []:
            try:
                listener(e)
            except Exception:
                log.exception("state listener failed")

    def drop_state(self, entity_id: str) -> None:
        self.states.pop(entity_id, None)

    def _session(self):
        if self._session_factory:
            return self._session_factory()
        import aiohttp
        return aiohttp.ClientSession(headers=HEADERS, timeout=aiohttp.ClientTimeout(total=20))

    async def _chart(self, session, symbol: str, rng: str, interval: str) -> dict:
        async with session.get(CHART_URL.format(symbol=symbol), params={"range": rng, "interval": interval}) as r:
            if r.status != 200:
                raise RuntimeError(f"HTTP {r.status}")
            data = await r.json()
        result = (data.get("chart") or {}).get("result")
        if not result:
            raise RuntimeError(((data.get("chart") or {}).get("error") or {}).get("description") or "no data")
        return result[0]

    async def poll(self) -> None:
        """Fetch every symbol once and tell listeners what changed."""
        async with self._session() as session:
            errors = []
            for entity_id, symbol in self.symbols.items():
                try:
                    result = await self._chart(session, symbol, "1d", "5m")
                    e, points = entity_from_chart(entity_id, symbol, result)
                except Exception as err:
                    errors.append(f"{symbol}: {err}")
                    continue
                self.points[entity_id] = points
                old = self.states.get(entity_id)
                self.states[entity_id] = e
                if not old or old.state != e.state or old.attributes != e.attributes:
                    for listener in self._listeners:
                        try:
                            listener(e)
                        except Exception:
                            log.exception("state listener failed")
            self.error = "; ".join(errors)
            if errors:
                log.warning("quotes: %s", self.error)

    async def _run(self) -> None:
        while True:
            try:
                await self.poll()
            except Exception as err:
                log.warning("quotes failed: %s", err)
            await asyncio.sleep(self._poll_s)

    def start(self) -> None:
        if self.symbols and not self._task:
            self._task = asyncio.create_task(self._run())

    async def stop(self) -> None:
        if self._task:
            self._task.cancel()
            self._task = None

    async def history(self, entity_id: str, start: float, end: float) -> list[tuple[float, float]]:
        """Prices for a graph: up to a day from the regular poll (5 minutes);
        up to 5 days at 15 minutes and longer at an hour, fetched when a
        graph asks and kept 15 minutes / an hour."""
        if entity_id not in self.symbols:
            return []
        span = end - start
        if span <= 86400:
            pts = self.points.get(entity_id, [])
        else:
            rng, interval, keep = ("5d", "15m", 900) if span <= 5 * 86400 else ("1mo", "1h", 3600)
            key = (entity_id, rng)
            cached = self._spans.get(key)
            if not cached or time.time() - cached[0] > keep:
                try:
                    async with self._session() as session:
                        result = await self._chart(session, self.symbols[entity_id], rng, interval)
                    cached = (time.time(), entity_from_chart(entity_id, self.symbols[entity_id], result)[1])
                    self._spans[key] = cached
                except Exception as err:
                    log.warning("quotes history %s: %s", entity_id, err)
                    cached = cached or (0, [])
            pts = cached[1]
        before = [p for p in pts if p[0] <= start][-1:]         # the price in force at start
        return before + [p for p in pts if start < p[0] <= end]


class WithFeeds(Backend):
    """A backend plus the hub's own feed entities. Everything not about a
    feed entity goes to the backend it wraps."""

    def __init__(self, inner: Backend, feeds: Feeds) -> None:
        self.inner = inner
        self.feeds = feeds
        self.name = inner.name

    def __getattr__(self, name):                 # set_state on the mock, and anything else
        return getattr(self.inner, name)

    async def start(self) -> None:
        await self.inner.start()
        self.feeds.start()

    async def stop(self) -> None:
        await self.feeds.stop()
        await self.inner.stop()

    def states(self) -> dict[str, EntityState]:
        return {**self.inner.states(), **self.feeds.states}

    def get(self, entity_id: str) -> EntityState | None:
        if feed_domain(entity_id):
            return self.feeds.states.get(entity_id)
        return self.inner.get(entity_id)

    def status(self) -> dict:
        return self.inner.status()

    def subscribe(self, listener) -> None:
        self.inner.subscribe(listener)
        self.feeds._listeners.append(listener)

    async def call_service(self, domain: str, service: str, data: dict) -> None:
        return await self.inner.call_service(domain, service, data)

    async def history(self, entity_id: str, start: float, end: float):
        if feed_domain(entity_id):
            return await self.feeds.history(entity_id, start, end)
        return await self.inner.history(entity_id, start, end)

    async def forecast(self, entity_id: str):
        return await self.inner.forecast(entity_id)

    # Alerts: from the house (HA events) and speech (HA's text-to-speech).
    def subscribe_alerts(self, listener) -> None:
        self.inner.subscribe_alerts(listener)

    async def tts_wav(self, message: str, engine: str | None = None) -> bytes | None:
        return await self.inner.tts_wav(message, engine)

    def time_zone(self) -> str | None:
        return self.inner.time_zone()

    async def fire_event(self, event: str, data: dict) -> None:
        await self.inner.fire_event(event, data)

    async def calendar_events(self, entity_id: str, start: float, end: float) -> list[dict]:
        return await self.inner.calendar_events(entity_id, start, end)

    async def todo_items(self, entity_id: str) -> list[dict]:
        return await self.inner.todo_items(entity_id)
