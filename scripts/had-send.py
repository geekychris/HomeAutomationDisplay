#!/usr/bin/env python3
"""Send messages and signs to the displays, through Home Assistant.

    had-send.py message "Dinner is ready"                     every display
    had-send.py message "Garage open" -s warning --to Kitchen  one display
    had-send.py message "Leak!" -s critical --to Kitchen --to Hall
    had-send.py sign --preset call --minutes 45               a ready-made sign
    had-send.py sign "Recording|until {until}" --style on_air --until 15:30
    had-send.py clear sign-call                               take a sign (or message) down
    had-send.py displays                                      the names you can send to
    had-send.py presets                                       the ready-made signs

--to takes a display's name (any capitalisation) or id, and can be given
more than once; leave it out for every display. A comma list works too:
--to "Kitchen, Hall".

It fires Home Assistant's had_message event (docs/sending.md), so it needs
only a long-lived access token: --token-file, HA_TOKEN_FILE or HA_TOKEN,
and HA_URL (default http://homeassistant.local:8123). Python 3.8+, nothing
to install.

Home Assistant accepts any event, so the hub's own checks cannot answer
here; this script checks severities, styles and sizes first. If a message
still does not appear, the hub says why in its log:
    scripts/ha-addon.py logs --grep had_message
"""
from __future__ import annotations

import argparse
import json
import os
import sys
import urllib.error
import urllib.request
from pathlib import Path

SEVERITIES = ("info", "notice", "warning", "critical")
# Words people use for a severity, and the one the hub knows.
ALIASES = {"error": "critical", "alert": "critical", "emergency": "critical", "fatal": "critical",
           "danger": "critical", "warn": "warning", "ok": "info", "success": "info", "debug": "info"}
STYLES = ("on_air", "quiet", "call", "focus", "grumpy", "info", "warning", "success", "dark")
SOUNDS = ("chime", "doorbell", "alarm", "timer", "none")
# The hub's built-in ready-made signs (the admin page can change the list;
# `presets` shows what it has now when it can).
PRESETS = {
    "onair": "ON AIR: recording in progress",
    "call": "ON A CALL",
    "focus": "TRYING TO FOCUS",
    "grumpy": "GRUMPY: do not enter",
    "dnd": "DO NOT DISTURB",
    "meeting": "IN A MEETING: back at ...",
    "quiet": "QUIET PLEASE: someone is sleeping",
    "away": "BACK SOON: back at ...",
    "welcome": "WELCOME: come on in",
}


def ha(method: str, url: str, token: str, body: dict | None = None):
    req = urllib.request.Request(url, method=method, data=json.dumps(body).encode() if body is not None else None,
                                 headers={"Authorization": f"Bearer {token}", "Content-Type": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=10) as r:
            return json.loads(r.read() or b"null")
    except urllib.error.HTTPError as err:
        sys.exit(f"Home Assistant said {err.code}: {err.read().decode(errors='replace')[:200]}")
    except (urllib.error.URLError, OSError) as err:
        print(f"cannot reach Home Assistant at {url.split('/api')[0]}: {err}", file=sys.stderr)
        sys.exit(2)


def displays_arg(values: list[str] | None):
    """--to Kitchen --to "Hall, Office" -> ["Kitchen", "Hall", "Office"]; none: every display."""
    out = []
    for v in values or []:
        out += [x.strip() for x in v.split(",") if x.strip()]
    return out or None


def severity(v: str) -> str:
    s = v.strip().lower()
    s = ALIASES.get(s, s)
    if s not in SEVERITIES:
        sys.exit(f"severity {v!r}: use {', '.join(SEVERITIES)} (or error/alert for critical, warn for warning)")
    return s


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0],
                                formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__.split("\n\n", 1)[1])
    p.add_argument("--url", default=os.environ.get("HA_URL", "http://homeassistant.local:8123"))
    p.add_argument("--token-file", default=os.environ.get("HA_TOKEN_FILE"))
    p.add_argument("-n", "--dry-run", action="store_true", help="print what would be sent")
    sub = p.add_subparsers(dest="cmd", required=True)

    def targets(sp):
        sp.add_argument("--to", action="append", metavar="DISPLAY",
                        help="a display's name or id (repeat, or a comma list); default every display")
        sp.add_argument("--id", help="an id: sending again with it replaces the message; clear takes it down")

    m = sub.add_parser("message", help="a message: popup and/or the Messages list")
    m.add_argument("text")
    m.add_argument("-t", "--title")
    m.add_argument("-s", "--severity", default="info", help="info (default), notice, warning, critical")
    m.add_argument("--popup", action=argparse.BooleanOptionalAction, default=None, help="pop up (default: by severity)")
    m.add_argument("--seconds", type=int, help="how long the popup stays; 0 until answered")
    m.add_argument("--ack", action=argparse.BooleanOptionalAction, default=None, help="needs acknowledging")
    m.add_argument("--list", action=argparse.BooleanOptionalAction, default=None, help="goes in the Messages list")
    m.add_argument("--sound", choices=SOUNDS)
    m.add_argument("--volume", type=int, help="0-100, of each display's own volume")
    m.add_argument("--speak", action="store_true", help="say it too (displays with a speaker)")
    m.add_argument("--expires", type=int, metavar="SECONDS", help="take it away after this long")
    targets(m)

    s = sub.add_parser("sign", help="a sign: a big notice, full screen or a banner")
    s.add_argument("text", nargs="?", help="lines separated by | ({until} becomes the end time)")
    s.add_argument("--preset", help="a ready-made sign: " + ", ".join(PRESETS))
    s.add_argument("--style", choices=STYLES)
    s.add_argument("-t", "--title")
    s.add_argument("--minutes", type=int, help="for this long")
    s.add_argument("--until", help="until a time: 15:30, or 2026-12-10T15:30")
    s.add_argument("--from", dest="start", help="from a time (default now)")
    s.add_argument("--banner", action="store_true", help="a strip at the top instead of full screen")
    targets(s)

    c = sub.add_parser("clear", help="take a message or sign down, by its id")
    c.add_argument("id", help="e.g. sign-call (a ready-made sign is sign-<key>), or a message's id")

    sub.add_parser("displays", help="the displays you can send to")
    sub.add_parser("presets", help="the ready-made signs")
    a = p.parse_args()

    if a.cmd == "presets":
        for k, v in PRESETS.items():
            print(f"{k:8} {v}")
        print("\n(the built-in list; the admin page can change it: Signs > Ready-made signs)")
        return 0

    token = os.environ.get("HA_TOKEN")
    if a.token_file:
        token = Path(a.token_file).expanduser().read_text().strip()
    if not token:
        sys.exit("give a token: --token-file, HA_TOKEN_FILE or HA_TOKEN")
    base = a.url.rstrip("/")

    if a.cmd == "displays":
        # The hub's notify entities name every display it knows.
        names = []
        for e in ha("GET", f"{base}/api/states", token) or []:
            eid = e.get("entity_id", "")
            if eid.startswith("notify.display_hub_message_to_") and eid != "notify.display_hub_message_to_all_displays":
                fn = e.get("attributes", {}).get("friendly_name", "")
                names.append((fn.split("Message to ", 1)[-1], eid))
        if not names:
            print("no displays found: is MQTT on (the hub's mqtt option, the Mosquitto add-on)?")
            return 1
        for n, eid in sorted(names):
            print(f"{n:40} {eid}")
        print("\nSend with --to \"<name>\" (any capitalisation). Ids (p4-..., cyd-...) work too.")
        return 0

    if a.cmd == "clear":
        data = {"id": a.id, "clear": True}
    elif a.cmd == "message":
        data = {"text": a.text, "severity": severity(a.severity)}
        for k in ("title", "seconds", "sound", "volume", "expires", "id"):
            if getattr(a, k) is not None:
                data[k] = getattr(a, k)
        for k in ("popup", "ack", "list"):
            if getattr(a, k) is not None:
                data[k] = getattr(a, k)
        if a.speak:
            data["speak"] = True
    else:
        if not a.preset and not a.text and not a.title:
            sys.exit("a sign needs --preset, some text or a --title")
        data = {"type": "sign"}
        if a.preset:
            data["preset"] = a.preset.lower()
        if a.text:
            data["text"] = "\n".join(x.strip() for x in a.text.split("|"))
        for k, v in (("style", a.style), ("title", a.title), ("minutes", a.minutes), ("until", a.until),
                     ("from", a.start), ("id", a.id)):
            if v is not None:
                data[k] = v
        if a.banner:
            data["layout"] = "banner"
    to = displays_arg(getattr(a, "to", None))
    if to:
        data["displays"] = to

    if a.dry_run:
        print(json.dumps(data, indent=1))
        return 0
    ha("POST", f"{base}/api/events/had_message", token, data)
    who = ", ".join(to) if to else "every display"
    what = {"clear": f"took down {a.id}", "message": "message sent", "sign": "sign sent"}[a.cmd]
    print(f"{what} ({who})" if a.cmd != "clear" else what)
    return 0


if __name__ == "__main__":
    sys.exit(main())
