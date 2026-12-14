#!/usr/bin/env python3
"""A menu for sending to the displays: messages, signs and calendars.

    scripts/had.py          (-n: show what it would send, send nothing)

It asks what you want to do, step by step, then runs scripts/had-send.py
and shows you the command it ran, so you can reuse it in your own scripts.
It needs what had-send.py needs: HA_TOKEN_FILE (or HA_TOKEN) and, if Home
Assistant isn't at homeassistant.local, HA_URL. Without a token it asks
for the token file's path.
"""
from __future__ import annotations

import importlib.util
import os
import shlex
import subprocess
import sys
from pathlib import Path

DRY = "-n" in sys.argv[1:] or "--dry-run" in sys.argv[1:]
HERE = Path(__file__).resolve().parent
SEND = HERE / "had-send.py"
spec = importlib.util.spec_from_file_location("had_send", SEND)
hs = importlib.util.module_from_spec(spec)
spec.loader.exec_module(hs)


def ask(prompt: str, default: str = "") -> str:
    try:
        v = input(f"{prompt}{f' [{default}]' if default else ''}: ").strip()
    except EOFError:
        print()
        sys.exit(0)
    return v or default


def yes(prompt: str, default: bool = False) -> bool:
    v = ask(f"{prompt} (y/n)", "y" if default else "n").lower()
    return v.startswith("y")


def choose(prompt: str, options: list[tuple[str, str]], default: str = "") -> str:
    """options: (key, label). Answer with the number or the key."""
    for i, (k, label) in enumerate(options, 1):
        print(f"  {i:2}. {label}")
    while True:
        v = ask(prompt, default)
        if v.isdigit() and 1 <= int(v) <= len(options):
            return options[int(v) - 1][0]
        if v in [k for k, _ in options]:
            return v
        print("  pick a number from the list")


def token() -> str:
    t = os.environ.get("HA_TOKEN")
    f = os.environ.get("HA_TOKEN_FILE")
    while not t:
        f = f or ask("Home Assistant token file (a long-lived access token)")
        try:
            t = Path(f).expanduser().read_text().strip()
            os.environ["HA_TOKEN_FILE"] = str(Path(f).expanduser())
        except OSError as err:
            print(f"  {err}")
            f = None
    return t


def base() -> str:
    return os.environ.get("HA_URL", "http://homeassistant.local:8123").rstrip("/")


_displays: list[tuple[str, str]] | None = None


def displays() -> list[tuple[str, str]]:
    """(name, notify entity) of every display the hub has announced."""
    global _displays
    if _displays is None:
        _displays = []
        for e in hs.ha("GET", f"{base()}/api/states", token()) or []:
            eid = e.get("entity_id", "")
            if eid.startswith("notify.display_hub_message_to_") and eid != "notify.display_hub_message_to_all_displays":
                fn = e.get("attributes", {}).get("friendly_name", "")
                _displays.append((fn.split("Message to ", 1)[-1], eid))
        _displays.sort()
    return _displays


def pick_displays() -> list[str]:
    """--to arguments: empty for every display."""
    ds = displays()
    if not ds:
        print("  (no display names from Home Assistant; sending to every display)")
        return []
    print("Which displays?")
    print("   0. every display")
    for i, (n, _) in enumerate(ds, 1):
        print(f"  {i:2}. {n}")
    while True:
        v = ask("Numbers, separated by spaces or commas", "0")
        nums = v.replace(",", " ").split()
        if nums == ["0"]:
            return []
        try:
            picked = [ds[int(x) - 1][0] for x in nums if 1 <= int(x) <= len(ds)]
        except ValueError:
            picked = []
        if picked and len(picked) == len(nums):
            return [a for n in picked for a in ("--to", n)]
        print("  pick numbers from the list")


def run(args: list[str]) -> None:
    if DRY:
        args = ["-n"] + args
    cmd = [sys.executable, str(SEND)] + args
    shown = "scripts/had-send.py " + " ".join(shlex.quote(a) for a in args)
    print(f"\n$ {shown}", flush=True)
    token()                                       # had-send.py reads HA_TOKEN_FILE / HA_TOKEN
    r = subprocess.run(cmd)
    if r.returncode:
        print(f"(failed, exit {r.returncode})")


def duration() -> list[str]:
    how = choose("For how long?", [("min", "a number of minutes"), ("until", "until a time"),
                                   ("open", "until taken down")], "1")
    if how == "min":
        return ["--minutes", ask("Minutes", "30")]
    if how == "until":
        return ["--until", ask("Until (15:30, or 2026-12-10T15:30)")]
    return []


# ------------------------------------------------------------------ actions

def message() -> None:
    text = ask("Message text")
    if not text:
        return
    args = ["message", text]
    title = ask("Title (optional)")
    if title:
        args += ["-t", title]
    sev = choose("Severity", [(s, s) for s in hs.SEVERITIES], "1")
    args += ["-s", sev]
    if yes("More options (popup, sound, how long it stays)?"):
        p = choose("Popup", [("default", "by severity (default)"), ("yes", "pop up"), ("no", "list only")], "1")
        if p != "default":
            args.append("--popup" if p == "yes" else "--no-popup")
        secs = ask("Seconds the popup stays (0: until answered; blank: default)")
        if secs:
            args += ["--seconds", secs]
        snd = choose("Sound", [("default", "default")] + [(s, s) for s in hs.SOUNDS], "1")
        if snd != "default":
            args += ["--sound", snd]
        if yes("Needs acknowledging?"):
            args.append("--ack")
        if yes("Say it out loud too?"):
            args.append("--speak")
        mid = ask("An id, so sending again replaces it (optional)")
        if mid:
            args += ["--id", mid]
    run(args + pick_displays())


def sign() -> None:
    opts = [(k, f"{k:8} {v}") for k, v in hs.PRESETS.items()] + [("custom", "your own text")]
    kind = choose("Which sign?", opts, "1")
    args = ["sign"]
    if kind == "custom":
        args.append(ask("Text, lines separated by | ({until} is the end time)", "Recording|until {until}"))
        args += ["--style", choose("Style", [(s, s) for s in hs.STYLES], "1")]
        title = ask("Big title (optional; default from the style)")
        if title:
            args += ["-t", title]
    else:
        args += ["--preset", kind]
    args += duration()
    if yes("As a banner along the top, instead of full screen?"):
        args.append("--banner")
    run(args + pick_displays())


def clear() -> None:
    opts = [(f"sign-{k}", f"sign-{k:8} {v}") for k, v in hs.PRESETS.items()]
    opts += [("quick", "a sign started on a display's Signs panel"), ("other", "another id (a message's --id)")]
    what = choose("Take down which?", opts, "1")
    if what == "quick":
        what = "quick-" + choose("Its style", [(s, s) for s in hs.STYLES], "1")
    elif what == "other":
        what = ask("Id")
        if not what:
            return
    run(["clear", what])


def calendar() -> None:
    known = sorted(p.stem for p in hs.CAL_DIR.glob("*.json"))
    if known:
        print("Calendars kept on this computer: " + ", ".join(known))
    name = ask("Calendar name (letters, digits, _)", known[0] if known else "studio").lower()
    act = choose("Do what?", [("add", "add an event"), ("drop", "remove events by title"),
                              ("file", "replace every event from a .ics or .json file"),
                              ("show", "show its events"), ("delete", "remove the calendar from the hub")], "1")
    args = ["calendar", name]
    if act == "add":
        args += ["--add", ask("Event title")]
        start = ask("Start (15:00 today, 2026-12-10 15:00, or 2026-12-10 for all day)")
        args += ["--start", start]
        if len(start) != 10:
            end = ask("End time, or blank to give minutes")
            args += ["--end", end] if end else ["--minutes", ask("Minutes", "60")]
        loc = ask("Location (optional)")
        if loc:
            args += ["--location", loc]
    elif act == "drop":
        args += ["--drop", ask("Remove events whose title contains")]
    elif act == "file":
        args += ["--file", ask("File (.ics or .json)")]
    elif act == "show":
        args.append("--show")
    elif act == "delete":
        if not yes(f"Remove calendar.had_{name} from the hub and this computer?"):
            return
        args.append("--delete")
    run(args)
    if act in ("add", "drop", "file"):
        print(f"Show it on a display: add a tile for calendar.had_{name} on the hub's admin page.")


def list_displays() -> None:
    ds = displays()
    for n, eid in ds:
        print(f"  {n:40} {eid}")
    if not ds:
        print("  none found: is MQTT on (the hub's mqtt option, the Mosquitto add-on)?")


def main() -> int:
    actions = [("message", "Send a message"), ("sign", "Put up a sign (ON AIR, on a call, ...)"),
               ("clear", "Take a sign or message down"), ("calendar", "Update a calendar"),
               ("displays", "List the displays"), ("quit", "Quit")]
    fns = {"message": message, "sign": sign, "clear": clear, "calendar": calendar, "displays": list_displays}
    try:
        while True:
            print("\nDisplays: what would you like to do?")
            a = choose("Choose", actions)
            if a == "quit":
                return 0
            fns[a]()
    except KeyboardInterrupt:
        print()
        return 0


if __name__ == "__main__":
    sys.exit(main())
