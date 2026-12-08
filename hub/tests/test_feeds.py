import unittest

from had_hub import entities as E
from had_hub.backends.mock import MockBackend
from had_hub.feeds import Feeds, WithFeeds, entity_from_chart, parse_symbols, previous_close

DAY = 86400


def chart(prices, start=1_700_000_000, step=300, meta=None):
    ts = [start + i * step for i in range(len(prices))]
    return {"meta": {"regularMarketPrice": prices[-1], "currency": "USD", "shortName": "Intuit Inc.",
                     **(meta or {})},
            "timestamp": ts, "indicators": {"quote": [{"close": prices}]}}


class FakeSession:
    def __init__(self, results):
        self.results = results

    async def __aenter__(self):
        return self

    async def __aexit__(self, *a):
        return False

    def get(self, url, params=None):
        symbol = url.rsplit("/", 1)[1]
        res = self.results[symbol]

        class R:
            status = 200

            async def __aenter__(s):
                return s

            async def __aexit__(s, *a):
                return False

            async def json(s):
                return {"chart": {"result": [res]}}
        return R()


class FeedTests(unittest.TestCase):
    def test_symbols(self):
        self.assertEqual(parse_symbols("INTU, nvda ^GSPC", ["USD/MXN", "eur-usd", "bogus"]),
                         {"stock.intu": "INTU", "stock.nvda": "NVDA", "stock._gspc": "^GSPC",
                          "fx.usd_mxn": "MXN=X", "fx.eur_usd": "EURUSD=X"})

    def test_entity(self):
        e, pts = entity_from_chart("stock.intu", "INTU", chart([270, 275, None, 273.77],
                                                               meta={"previousClose": 276.65}))
        self.assertEqual(e.state, "273.77")
        self.assertEqual(e.attributes["friendly_name"], "Intuit Inc. (INTU)")
        self.assertEqual(e.attributes["change_pct"], -1.04)
        self.assertEqual(len(pts), 3)
        fx, _ = entity_from_chart("fx.usd_mxn", "MXN=X", chart([19.7], meta={"currency": "MXN", "previousClose": 19.6}))
        self.assertEqual((fx.attributes["friendly_name"], fx.attributes["unit_of_measurement"]), ("USD to MXN", "MXN"))

    def test_previous_close_over_days(self):
        # Two days of points and no previousClose: the last price of the day before.
        pts = [(0 * DAY + 50000, 10.0), (0 * DAY + 60000, 11.0), (1 * DAY + 50000, 12.0)]
        self.assertEqual(previous_close({"chartPreviousClose": 5}, pts), 11.0)
        self.assertEqual(previous_close({"chartPreviousClose": 5}, pts[:2]), 5)

    def test_tile_shows_change_in_colour(self):
        e, _ = entity_from_chart("stock.nvda", "NVDA", chart([130.87], meta={"previousClose": 138.81}))
        m = E.state_msg("stock.nvda", e)
        self.assertEqual((m["val"], m["unit"], m["txt"], m["lvl"], m["num"]),
                         ("130.87", "USD", "-5.72% today", E.LEVEL_BAD, 130.87))
        self.assertTrue(E.can_view("stock.nvda", "graph"))
        self.assertEqual(E.tile_kind("fx.usd_mxn"), "sensor")


class FeedBackendTests(unittest.IsolatedAsyncioTestCase):
    async def test_poll_and_route(self):
        feeds = Feeds({"stock.intu": "INTU"},
                      session_factory=lambda: FakeSession({"INTU": chart([270, 273.77], meta={"previousClose": 276.65})}))
        backend = WithFeeds(MockBackend(tick=0, seed=1), feeds)
        seen = []
        backend.subscribe(seen.append)
        self.assertEqual(backend.get("stock.intu").state, "unavailable")     # listed before the first poll
        await feeds.poll()
        self.assertEqual(backend.get("stock.intu").state, "273.77")
        self.assertEqual([e.entity_id for e in seen], ["stock.intu"])
        self.assertIn("light.kitchen", backend.states())                     # the house is still there
        self.assertIn("stock.intu", backend.states())
        start = 1_700_000_000
        self.assertEqual(await backend.history("stock.intu", start - 10, start + 400),
                         [(start, 270.0), (start + 300, 273.77)])


if __name__ == "__main__":
    unittest.main()
