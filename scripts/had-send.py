#!/usr/bin/env python3
"""Send messages and signs to the displays, through Home Assistant.

    had-send.py message "Dinner is ready"                     every display
    had-send.py message "Garage open" -s warning --to Kitchen  one display
    had-send.py message "Leak!" -s critical --to Kitchen --to Hall
    had-send.py sign --preset call --minutes 45               a ready-made sign
    had-send.py sign "Recording|until {until}" --style on_air --until 15:30
    had-send.py clear sign-call                               take a sign (or message) down
    had-send.py video "Add salt to the softener" --to Kitchen  play a library video
    had-send.py video vault_big_buck_bunny --volume 40        a video vault video (vault_<id>)
    had-send.py video https://nas.local/intro.mp4 --name Intro any URL ffmpeg plays
    had-send.py video-stop --to Kitchen                       stop it
    had-send.py videos --vault http://192.168.1.219:31970     what the vault has ready (VAULT_TOKEN)
    had-send.py displays                                      the names you can send to
    had-send.py presets                                       the ready-made signs
    had-send.py calendar studio --add "Recording" --start 15:00 --minutes 90
    had-send.py calendar studio --file events.ics             replace it from a file
    had-send.py calendar studio --show | --drop Recording | --delete

--to takes a display's name (any capitalisation) or id, and can be given
more than once; leave it out for every display. A comma list works too:
--to "Kitchen, Hall".

It fires Home Assistant's had_message event (docs/sending.md), or
had_video / had_video_stop (docs/video.md), so it needs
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
import datetime as dt
import json
import os
import re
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


CAL_DIR = Path(os.environ.get("HAD_CALENDARS", "~/.config/had/calendars")).expanduser()
CAL_NAME = re.compile(r"^[a-z0-9_]{1,24}$")


def when(v: str, base: dt.datetime | None = None) -> dt.datetime:
    """15:00 (today), 2026-12-10 15:00, 2026-12-10T15:00[+offset]."""
    v = v.strip()
    if re.fullmatch(r"\d{1,2}:\d\d", v):
        h, m = map(int, v.split(":"))
        return (base or dt.datetime.now()).replace(hour=h, minute=m, second=0, microsecond=0)
    try:
        return dt.datetime.fromisoformat(v.replace(" ", "T", 1).replace("Z", "+00:00"))
    except ValueError:
        sys.exit(f"time {v!r}: use 15:00, 2026-12-10 15:00 or 2026-12-10T15:00")


def ics_events(text: str) -> list[dict]:
    """The VEVENTs of an .ics file. Times with a TZID are read as the house's
    time zone; UTC (...Z) and dates (all day) are exact."""
    lines = []
    for raw in text.splitlines():
        if raw[:1] in (" ", "\t") and lines:
            lines[-1] += raw[1:]
        else:
            lines.append(raw)

    def value(v: str):
        v = v.strip()
        if re.fullmatch(r"\d{8}", v):
            return f"{v[:4]}-{v[4:6]}-{v[6:]}"
        m = re.fullmatch(r"(\d{4})(\d\d)(\d\d)T(\d\d)(\d\d)(\d\d)(Z?)", v)
        return f"{m[1]}-{m[2]}-{m[3]}T{m[4]}:{m[5]}:{m[6]}{m[7]}" if m else v

    def unescape(v: str) -> str:
        return v.replace("\\n", " ").replace("\\N", " ").replace("\\,", ",").replace("\\;", ";").replace("\\\\", "\\")

    out, ev = [], None
    for ln in lines:
        if ln.startswith("BEGIN:VEVENT"):
            ev = {}
        elif ln.startswith("END:VEVENT") and ev is not None:
            if "start" in ev:
                out.append(ev)
            ev = None
        elif ev is not None and ":" in ln:
            key, v = ln.split(":", 1)
            key = key.split(";", 1)[0].upper()
            if key == "DTSTART":
                ev["start"] = value(v)
            elif key == "DTEND":
                ev["end"] = value(v)
            elif key == "SUMMARY":
                ev["summary"] = unescape(v)
            elif key == "LOCATION":
                ev["location"] = unescape(v)
    return out


def cal_file(name: str) -> Path:
    return CAL_DIR / f"{name}.json"


def cal_load(name: str) -> dict:
    try:
        return json.loads(cal_file(name).read_text())
    except (OSError, ValueError):
        return {"name": name.replace("_", " ").title(), "events": []}


def cal_save(name: str, cal: dict) -> None:
    CAL_DIR.mkdir(parents=True, exist_ok=True)
    cal_file(name).write_text(json.dumps(cal, indent=1, ensure_ascii=False))


def cal_end(ev: dict) -> float:
    """When an event ends, roughly (for pruning old ones)."""
    try:
        v = str(ev.get("end") or ev.get("start"))
        d = dt.datetime.fromisoformat(v.replace("Z", "+00:00"))
        return (d if d.tzinfo else d.astimezone()).timestamp() + (86400 if len(v) == 10 else 0)
    except ValueError:
        return float("inf")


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

    k = sub.add_parser("calendar", help="update a calendar the hub shows as calendar.had_<name>",
                       description="Kept on this computer in ~/.config/had/calendars/<name>.json, and sent "
                                   "whole (retained) to MQTT topic had/calendar/<name> through Home Assistant.")
    k.add_argument("name", help="up to 24 letters, digits and _: the entity is calendar.had_<name>")
    k.add_argument("--title", help="the calendar's display name (default from the name)")
    k.add_argument("--add", metavar="TITLE", help="add an event")
    k.add_argument("--start", help="with --add: 15:00 (today), 2026-12-10 15:00, or a date for all day")
    k.add_argument("--end", help="with --add: an end time (or use --minutes)")
    k.add_argument("--minutes", type=int, help="with --add: how long (default 60)")
    k.add_argument("--location")
    k.add_argument("--drop", metavar="TEXT", help="remove events whose title contains TEXT")
    k.add_argument("--file", help="replace every event from a .ics or .json file")
    k.add_argument("--show", action="store_true", help="list the events kept here; send nothing")
    k.add_argument("--delete", action="store_true", help="remove the calendar from the hub")

    v = sub.add_parser("video", help="play a video on the displays that play video")
    v.add_argument("what", help="a library video's name, id or number; vault_<id> for a vault video; or a URL")
    v.add_argument("--name", help="what the display shows (default: the library name or file name)")
    v.add_argument("--volume", type=int, help="0-100: the display's volume while it plays")
    v.add_argument("--start", type=float, help="seconds into the video")
    v.add_argument("--loop", action="store_true", help="again and again until stopped")
    v.add_argument("--hub", help="send straight to a hub (http://host:8390) instead of through Home Assistant; "
                                 "the hub must let this computer in (its lan_admin option)")
    v.add_argument("--to", action="append", metavar="DISPLAY",
                   help="a display's name or id (repeat, or a comma list); default every display that plays video")
    vs = sub.add_parser("video-stop", help="stop the video on the displays")
    vs.add_argument("--hub", help="straight to a hub instead of through Home Assistant")
    vs.add_argument("--to", action="append", metavar="DISPLAY")
    vl = sub.add_parser("videos", help="the videos you can play: a video vault's, or a hub's library")
    vl.add_argument("--vault", default=os.environ.get("VAULT_URL"),
                    help="a video vault (or VAULT_URL); its token in VAULT_TOKEN or VAULT_TOKEN_FILE")
    vl.add_argument("--hub", help="a hub (http://host:8390) whose library to list")
    sub.add_parser("displays", help="the displays you can send to")
    sub.add_parser("presets", help="the ready-made signs")
    a = p.parse_args()

    if a.cmd == "presets":
        for k, v in PRESETS.items():
            print(f"{k:8} {v}")
        print("\n(the built-in list; the admin page can change it: Signs > Ready-made signs)")
        return 0

    if a.cmd in ("video", "video-stop", "videos"):
        r = video(a)
        if r is not None:
            return r

    token = os.environ.get("HA_TOKEN")
    if a.token_file:
        token = Path(a.token_file).expanduser().read_text().strip()
    if not token and not (a.cmd == "calendar" and (a.show or a.dry_run)):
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

    if a.cmd == "calendar":
        return calendar(a, base, token)
    if a.cmd in ("video", "video-stop"):
        event = "had_video" if a.cmd == "video" else "had_video_stop"
        data = video_data(a)
        if a.dry_run:
            print(f"{event}: {json.dumps(data, indent=1)}")
            return 0
        ha("POST", f"{base}/api/events/{event}", token, data)
        print(f"{event} sent ({', '.join(data['display']) if 'display' in data else 'every display'})")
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


def video_data(a) -> dict:
    """The had_video / had_video_stop event data (docs/video.md)."""
    data = {}
    if a.cmd == "video":
        if re.match(r"^(https?|rtsps?|rtmps?)://", a.what):
            data["url"] = a.what
        else:
            data["video"] = a.what
        for k in ("name", "volume", "start"):
            if getattr(a, k) is not None:
                data[k] = getattr(a, k)
        if a.loop:
            data["loop"] = True
    to = displays_arg(a.to)
    if to:
        data["display"] = to
    return data


def plain(method: str, url: str, headers: dict | None = None, body: dict | None = None):
    """A JSON request to a hub or a vault (not Home Assistant)."""
    h = {"Content-Type": "application/json", **(headers or {})}
    req = urllib.request.Request(url, method=method, headers=h,
                                 data=json.dumps(body).encode() if body is not None else None)
    try:
        with urllib.request.urlopen(req, timeout=20) as r:
            return json.loads(r.read() or b"null")
    except urllib.error.HTTPError as err:
        sys.exit(f"{url.split('/api')[0]} said {err.code}: {err.read().decode(errors='replace')[:200]}")
    except (urllib.error.URLError, OSError) as err:
        sys.exit(f"cannot reach {url.split('/api')[0]}: {err}")


def video(a):
    """Video commands that skip Home Assistant: --hub, and listing. None:
    go on and send through Home Assistant."""
    if a.cmd == "videos":
        if a.vault and not a.hub:
            tok = os.environ.get("VAULT_TOKEN", "")
            if os.environ.get("VAULT_TOKEN_FILE"):
                tok = Path(os.environ["VAULT_TOKEN_FILE"]).expanduser().read_text().strip()
            if not tok:
                sys.exit("the vault needs its API token: VAULT_TOKEN or VAULT_TOKEN_FILE")
            got = plain("GET", a.vault.rstrip("/") + "/api/v1/videos", {"Authorization": f"Bearer {tok}"})
            vids = got.get("videos") or []
            for v in vids:
                vid = "vault_" + re.sub(r"[^a-z0-9_]+", "_", v["id"].lower()).strip("_")
                state = v.get("state", "")
                print(f"{vid:36} {v.get('name', ''):40} {'' if state == 'ready' else state}")
            if not vids:
                print("the vault has no videos yet")
            print("\nPlay one with: had-send.py video <id> --to <display>  (the hub needs video_vault_url set)")
            return 0
        if a.hub:
            got = plain("GET", a.hub.rstrip("/") + "/api/videos")
            for v in got.get("videos") or []:
                print(f"{v['id']:36} {v['name']}")
            for v in (got.get("vault") or {}).get("videos") or []:
                print(f"{v['id']:36} {v['name']}  (vault)")
            if (got.get("vault") or {}).get("error"):
                print(f"the vault: {got['vault']['error']}")
            return 0
        sys.exit("say where to list from: --vault URL (or VAULT_URL), or --hub URL")
    if not a.hub:
        return None
    data = video_data(a)
    if "display" not in data:
        data["display"] = "all"
    path = "/api/video" if a.cmd == "video" else "/api/video/stop"
    if a.dry_run:
        print(f"POST {a.hub.rstrip('/')}{path}: {json.dumps(data, indent=1)}")
        return 0
    got = plain("POST", a.hub.rstrip("/") + path, body=data)
    shown = got.get("displays") or []
    if a.cmd == "video":
        print(f"playing on {', '.join(shown)}" if shown else "no display that plays video is connected")
    else:
        print(f"stopped on {', '.join(shown)}" if shown else "nothing was playing")
    return 0


def calendar(a, base: str, token: str | None) -> int:
    name = a.name.strip().lower()
    if not CAL_NAME.match(name):
        sys.exit("a calendar name: up to 24 lowercase letters, digits and _")
    topic = f"had/calendar/{name}"
    if a.delete:
        if a.dry_run:
            print(f"publish (retained) to {topic}: empty")
            return 0
        ha("POST", f"{base}/api/services/mqtt/publish", token, {"topic": topic, "payload": "", "retain": True})
        cal_file(name).unlink(missing_ok=True)
        print(f"calendar.had_{name} removed")
        return 0

    cal = cal_load(name)
    if a.title:
        cal["name"] = a.title
    if a.file:
        text = Path(a.file).expanduser().read_text()
        if a.file.lower().endswith(".ics"):
            cal["events"] = ics_events(text)
        else:
            data = json.loads(text)
            cal["events"] = data.get("events", []) if isinstance(data, dict) else data
            if isinstance(data, dict) and data.get("name") and not a.title:
                cal["name"] = data["name"]
    if a.drop:
        before = len(cal["events"])
        cal["events"] = [e for e in cal["events"] if a.drop.lower() not in str(e.get("summary", "")).lower()]
        print(f"dropped {before - len(cal['events'])} event(s)")
    if a.add:
        if not a.start:
            sys.exit("--add needs --start")
        ev = {"summary": a.add}
        if re.fullmatch(r"\d{4}-\d\d-\d\d", a.start.strip()):
            ev["start"] = a.start.strip()                       # all day
            if a.end:
                ev["end"] = a.end.strip()
        else:
            s0 = when(a.start)
            e0 = when(a.end, s0) if a.end else s0 + dt.timedelta(minutes=a.minutes or 60)
            if e0 <= s0:
                e0 += dt.timedelta(days=1)                      # 23:00 to 01:00
            ev["start"], ev["end"] = s0.isoformat(timespec="minutes"), e0.isoformat(timespec="minutes")
        if a.location:
            ev["location"] = a.location
        cal["events"].append(ev)
    # Events over for a day are forgotten; the hub keeps up to 200.
    cutoff = dt.datetime.now().timestamp() - 86400
    cal["events"] = sorted((e for e in cal["events"] if cal_end(e) > cutoff), key=lambda e: str(e.get("start")))[:200]

    if a.show:
        print(f"{cal['name']} (calendar.had_{name}), {len(cal['events'])} event(s):")
        for e in cal["events"]:
            print(f"  {str(e.get('start')):17} to {str(e.get('end', '')):17} {e.get('summary', '')}"
                  + (f"  @ {e['location']}" if e.get("location") else ""))
        return 0
    payload = json.dumps(cal, ensure_ascii=False)
    if a.dry_run:
        print(f"publish (retained) to {topic}:\n{json.dumps(cal, indent=1, ensure_ascii=False)}")
        return 0
    ha("POST", f"{base}/api/services/mqtt/publish", token, {"topic": topic, "payload": payload, "retain": True})
    cal_save(name, cal)
    print(f"calendar.had_{name} updated: {len(cal['events'])} event(s)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
