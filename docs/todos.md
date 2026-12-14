# To-do lists

A to-do tile shows a list of things to do, such as schoolwork, chores or
shopping, with when each is due. Tap an item on the display to tick it off.
It needs firmware 0.12.0 and hub 0.12.0.

- **A normal tile** shows how many items are left, how many are late or due
  today, and the next three, in red if late and amber if due today.
- **A wide tile** lists the items with a tick box each, and when each is
  due: "Late, yesterday", "Today 17:00", "Tomorrow", "Fri", "14 Dec".
- **A whole-page tile** (tick **Whole page** on the admin page) is that
  list filling the page, in bigger type. This suits a display in a child's
  room.
- **Tapping an item** in a list ticks it. Tapping it again unticks it, so a
  wrong tap is easy to undo.
- **Tapping anywhere else on the tile** opens the list full screen.

Items are listed in this order:
- open items, by due date, with items marked important (shown with "!")
  first on the same date, and items with no date last;
- then items done in the last two days, struck through.

On the admin page, a to-do tile's options are:

- **Whole page.**
- **Done items:** untick it to leave done items off the tile.
- **+ another list:** up to three more lists on the same tile, each in its
  own colour. For example, a child's schoolwork and their chores together.

## Where the lists come from

### Home Assistant to-do lists

Any `todo.*` entity works:

- Home Assistant's own **Local To-do** (Settings → Devices & services → Add
  integration → Local To-do): one list per person or per kind of job,
  edited in Home Assistant's To-do lists panel or its phone app;
- Google Tasks, Todoist, Microsoft To Do, CalDAV (Nextcloud, iCloud
  reminders), and other to-do integrations;
- the Shopping List.

A tick on the display ticks the item in Home Assistant
(`todo.update_item`). The hub reads each list again when Home Assistant
says it changed, and at least every 5 minutes.

Home Assistant doesn't say when an item was done, so a tile shows up to 8
done items from a Home Assistant list, whatever their age. Clear done
items in Home Assistant, or untick **Done items** on the tile.

### From a service of your own

A service outside Home Assistant can push lists to the hub. Each becomes an
entity `todo.had_<name>`. A tick on a display goes back to the service as
an MQTT message, so the service stays the source of truth. The service can
also have a parent confirm a ticked item.

```sh
mosquitto_pub -r -q 1 -t had/todo/sam_school -m '{"name": "Schoolwork", "rev": 1, "items": [
  {"id": "b2f1", "title": "Maths worksheet p. 12", "due": "2026-12-14", "priority": 1},
  {"id": "c7a0", "title": "Read chapter 4", "due": "2026-12-15T17:00:00-08:00"}]}'
mosquitto_sub -t 'had/todo/+/event'          # ticks from the displays
```

[todo-service.md](todo-service.md) is the full contract, written for
whoever builds such a service: the list and item format, `rev`, tick
events, and what to do when a tick and a new list cross. It also describes
the service: people, repeating chores, its own REST API and its web page.

An item's `due` is a date (due by the end of that day), or a date and time.
Without an offset, the house's time zone is used.

## One display per person

For a display in a child's room:

1. Make their lists: in Home Assistant (Local To-do: "Sam's schoolwork" and
   "Sam's chores"), or in your own service.
2. On the hub's admin page, open the display and add a page with a to-do
   tile for one list. Tick **Whole page**, and add the other list with
   **+ another list**.
3. Put that page first, so it's what the display shows.

A kitchen display can show everyone's lists as smaller tiles on one page.

## Limits

- **Items a tile gets:** 80 on the 9" (firmware 0.12.11; 30 before), 12
  on the small boards. Open items come first, the most overdue at the top;
  then up to 8 done ones. A longer list ends with "+ N more not shown", and
  its counts still include every open item. A list scrolls: drag it on the
  tile or full screen.
- **To-do tiles per display:** 4 on the 9", 2 on the small boards.
- **Older firmware** (before 0.12.0) doesn't get to-do tiles.
