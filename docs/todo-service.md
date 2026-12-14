# To-do service: specification

This specifies a service that manages to-do lists (schoolwork, chores,
errands) for the people in a house and feeds them to the displays. It is
written for whoever builds the service. The displays and their hub (the
Display Hub add-on in Home Assistant) are already built and are not part of
the work, apart from the contract in [Talking to the hub](#talking-to-the-hub).

## What it is for

- **Several lists, several people.** For example, Sam's schoolwork, Sam's
  chores, the house shopping list, and a parent's errands.
- **A display per room.** The display in Sam's room shows Sam's lists. The
  kitchen display might show everyone's chores for today.
- **Due dates.** Each item can have a due date or a due time. The display
  shows what's overdue, what's due today, and what's coming up.
- **Ticking things off on the display.** Sam taps an item on the display to
  mark it done. The service hears about it and records it.
- **Parents manage it all** from a web page or phone: they add items, set
  chores that repeat, and see what's been done.

## The service's parts

1. **A store** of people, lists, items and repeating chores.
2. **A web page** for managing them, usable on a phone.
3. **A REST API** behind the page, so scripts and Home Assistant automations
   can add items too.
4. **A link to the hub** over MQTT: it publishes each list whenever the list
   changes, and listens for items ticked off on a display.

It runs on the home network. It can be a Home Assistant add-on, a container,
or a small server elsewhere on the network. It needs the Home Assistant
MQTT broker (the Mosquitto add-on), with a login of its own.

## Data model

### Person

| Field | Type | Notes |
|---|---|---|
| `id` | string | `[a-z0-9_]{1,24}`, e.g. `sam` |
| `name` | string | Shown to people, e.g. "Sam" |
| `colour` | string | `#rrggbb`, optional: their colour on shared displays |

### List

| Field | Type | Notes |
|---|---|---|
| `id` | string | `[a-z0-9_]{1,24}`, e.g. `sam_school`. It becomes the hub entity `todo.had_<id>`. |
| `name` | string | Up to 31 characters, e.g. "Sam's schoolwork" |
| `owner` | person id | Optional. The person the list is for. |
| `kind` | string | Optional label: `school`, `chores`, `shopping`, `other` |
| `confirm` | bool | Optional. When true, an item ticked on a display waits for a parent to confirm it (see [Confirming](#confirming-optional)). |

### Item

| Field | Type | Notes |
|---|---|---|
| `id` | string | Unique within the list, stable for the item's life, up to 36 characters (a UUID is fine). |
| `title` | string | Up to 60 characters, e.g. "Maths worksheet p. 12" |
| `notes` | string | Optional, up to 200 characters |
| `due` | string | Optional. A date (`2026-12-14`: due by the end of that day) or a date-time with an offset (`2026-12-14T17:00:00-08:00`) |
| `assignee` | person id | Optional. Defaults to the list's owner. |
| `status` | string | `open`, `done`, or `checking` (done on a display, waiting for a parent) |
| `done_at` | string | Date-time it was done, when it's done |
| `priority` | int | Optional: 0 normal, 1 important (shown with a mark) |
| `created`, `updated` | string | Date-times, for the service's own use |

### Repeating chores

The service expands repeating chores into items. The hub and the displays
only ever see concrete items.

A rule has the item's fields plus a schedule, for example: every day; every
weekday; Mondays and Thursdays; or the 1st of the month. It also has a due
time, or "by the end of the day". The service creates each occurrence ahead
of time (at least the next 7 days, or the next one, whichever is further),
with its own item id. A missed occurrence stays open and shows as overdue.
It isn't merged with the next one.

## Talking to the hub

The hub is the bridge to the displays. The service never talks to a display
directly.

### Publishing a list

Every time a list changes (an item is added, edited, ticked or removed, a
repeating chore is created, or a day passes), publish the **whole list**:

- **Topic:** `had/todo/<list id>`
- **Retained:** yes. The hub, after a restart, gets every list straight
  away.
- **QoS:** 1

```json
{
  "name": "Sam's schoolwork",
  "owner": "sam",
  "rev": 418,
  "items": [
    {"id": "b2f1", "title": "Maths worksheet p. 12", "due": "2026-12-14",
     "status": "open", "priority": 1},
    {"id": "c7a0", "title": "Read chapter 4", "due": "2026-12-15T17:00:00-08:00",
     "status": "open", "notes": "The Hobbit"},
    {"id": "d9e3", "title": "Spelling list", "due": "2026-12-12",
     "status": "done", "done_at": "2026-12-12T16:20:00-08:00"}
  ]
}
```

- **`rev`** is a number that goes up with every change to the list. The hub
  uses it to tell a newer list from an older one (see
  [Ticks and races](#ticks-and-races)).
- **What to include:** every open item, and done items from the last 2
  days, so the display can show "done today" and offer undo. Leave older
  done items out.
- **At most 100 items.** If there are more, leave out the open items due
  furthest ahead.
- **To remove a list,** publish an empty retained message to its topic.

The same list can be sent over HTTP instead:
`PUT http://<hub>:8390/api/todos/push/<list id>` with the same JSON. It
needs the hub's `lan_admin` option, or Home Assistant's ingress.
`DELETE` on the same address removes the list. MQTT is preferred, because
the hub gets the lists back after a restart.

### Hearing about ticks

When someone ticks an item, unticks it, or presses undo on a display, the
hub publishes:

- **Topic:** `had/todo/<list id>/event`
- **Retained:** no. **QoS:** 1, so subscribe with QoS 1 and a persistent
  session (clean session off, a fixed client id). Ticks made while the
  service was down are then delivered when it comes back.

```json
{"item": "b2f1", "action": "done", "rev": 418,
 "display": "p4-e1a46f", "display_name": "Sam's room",
 "at": "2026-12-13T16:05:12-08:00"}
```

- **`action`:** `done` or `open` (undo, or unticked).
- **`rev`:** the list's `rev` the display was showing when it was tapped.

The hub also fires the same data as a Home Assistant event, `had_todo`
(with `list` added), so automations can react. For example: "when Sam
finishes all of today's chores, announce it".

**What the service does with an event:**
1. Set the item's status. If the list has `confirm` on, set it to
   `checking`; otherwise `done`, with `done_at` from `at`.
2. Publish the list again, with a higher `rev`.
3. **Unknown item ids** (an item deleted meanwhile): ignore them, and
   publish the list anyway so the display catches up.

### Ticks and races

The service is the source of truth. The hub shows a tick on the display
straight away, before the service answers. Then:

- **The hub keeps its tick** until a list arrives with a `rev` greater than
  the event's `rev` (the service has seen it), or for 10 minutes, whichever
  comes first.
- **A list published in the meantime**, with the old `rev` or one that
  doesn't reflect the tick, doesn't undo it on the display.
- **If the service is down,** ticks still show for 10 minutes, then go
  back. Every tick is in MQTT's queue for the service, and the service
  applies them when it comes back.

## Confirming (optional)

For a list with `confirm` on, an item ticked on a display becomes
`checking`. The display shows it as done but waiting, in a different
colour. A parent then confirms it in the web page, which makes it `done`,
or sends it back, which makes it `open` again, with an optional note shown
on the item.

## The service's REST API

For the web page, scripts, and Home Assistant's `rest_command`. JSON in and
out. Every request needs an `Authorization: Bearer <token>` header; tokens
are made in the web page.

| Method and path | What it does |
|---|---|
| `GET /api/people`, `POST /api/people`, `PATCH`/`DELETE /api/people/{id}` | People |
| `GET /api/lists`, `POST /api/lists`, `PATCH`/`DELETE /api/lists/{id}` | Lists |
| `GET /api/lists/{id}/items?status=open\|done\|checking\|all` | A list's items |
| `POST /api/lists/{id}/items` | Add an item |
| `PATCH /api/lists/{id}/items/{item}` | Edit: title, due, status, ... |
| `DELETE /api/lists/{id}/items/{item}` | Remove |
| `POST /api/lists/{id}/items/{item}/confirm`, `/reject` | For lists with `confirm` |
| `GET /api/repeats`, `POST /api/repeats`, `PATCH`/`DELETE /api/repeats/{id}` | Repeating chores |
| `GET /api/today?person=sam` | What's due today and overdue, across lists |
| `POST /api/publish` | Publish every list to the hub again |

Every change through the API publishes the affected list.

## The web page

- **Today:** per person, what's overdue, due today, and done today.
- **Per list:** items in due-date order. Add items in one line: a title, plus
  an optional due date such as "fri" or "tomorrow 5pm".
- **Repeating chores:** the rules, with the next few dates for each.
- **To confirm:** items ticked on a display and waiting.
- **History:** what was done when, per person, for the last 30 days.
- **Phone first:** large tap targets. It doesn't need to show the hub's
  displays.

## What it must handle

- **Time zone:** the house's, the same as Home Assistant's. Dates without a
  time are due by the end of that day in that zone.
- **A new day:** republish every list just after midnight, and after
  creating the day's repeating chores, so "today" and "overdue" move on.
- **Restarts:** keep everything in the store (SQLite is enough). On
  start-up, publish every list.
- **Limits:** 24 people, 50 lists, 100 items per published list, titles of
  60 characters. Trim, don't fail.

## Testing it without a display

```sh
# what the service publishes
mosquitto_sub -h homeassistant.local -u USER -P PASS -v -t 'had/todo/#'
# pretend a display ticked item b2f1
mosquitto_pub -h homeassistant.local -u USER -P PASS -q 1 -t had/todo/sam_school/event \
  -m '{"item": "b2f1", "action": "done", "rev": 418, "display": "test", "at": "2026-12-13T16:05:12-08:00"}'
```

After the tick, the service should publish `had/todo/sam_school` again with
`b2f1` done and a higher `rev`.
