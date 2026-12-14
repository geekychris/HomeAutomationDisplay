# Request: show the Planner's to-do lists on the displays

From the cloud-stack operator session, 2026-12-14, at Chris's request. This file is a prompt for whoever works on this repository next. It's untracked; commit or delete it as you like.

## Where things stand

- **The Planner** (automations repo, `cmd/planner`, docs/PLANNER.md "The HAD contract") already publishes to-do lists the way [docs/todo-service.md](../todo-service.md) describes:
  - **List topics:** retained `had/todo/<slug>`, carrying name, `rev` and items with id, title, notes, due, priority, done and assignee.
  - **Ticks:** it listens for them on `had/todo/<slug>/event`.
- **Two lists are live now:**
  - `chris_todo`: "Chris to-do", 3 open items.
  - `kyle_school`: "Kyle school", 39 items from Canvas. 37 are missing or not turned in and 2 are due soon, and most are overdue.
- **The installed hub can't show them yet.** The living room display ("Big 9 inch living room display", id `p4-e1a46f`, fw 0.12.10, 1024x600) runs a hub whose `/api/entities` has no `todo.*` entities, and its docs/entities.md still lists `todo` as unsupported.
  - Its "To-do" page shows only the Planner's Home Assistant count sensors: `sensor.planner_chris_to_do_*` and `sensor.planner_kyle_school_*` (open, due today and overdue).
  - Chris's comment: "the todo just says 3 items but doesn't show the items".
- **This repo:** the uncommitted docs/todos.md and docs/todo-service.md describe exactly the right feature (hub and firmware 0.12.0). It's in progress on a branch and hasn't been released yet.

## What's needed

1. **Finish and release** the hub and firmware to-do support described in docs/todos.md: `had/todo/+` lists become `todo.had_<slug>` entities, HA `todo.*` entities work too, and there are tiles (normal, wide, whole page) where a tap ticks an item.
2. **Check against the real payload.** Subscribe to `had/todo/#` on the house broker and confirm the Planner's retained messages parse:
   - field names, the type of `priority` (the Planner's item API rejected a string, so it's probably a number), `due` as a date or date-time, and `rev`;
   - how an empty payload (a list that's been removed) is handled.

   If the Planner differs from docs/todo-service.md, write down exactly how. The Planner side is ticket AUTO-95 in cloud-stack's tracker, project AUTO.
3. **Check that ticks round-trip.** Tapping an item on the display publishes the event. The Planner then marks the item done and republishes with a higher `rev`, and the tile shows it done. Check with `GET /api/v1/lists/<id>/items` on the Planner, the `planner-lab` NodePort 31237 on mp2, which needs an admin token.
4. **Long lists.** `kyle_school` has 39 items and the 9" limit is 30. Show overdue items first by due date, then "+ N more". Full screen should let you scroll through all of them.
5. **Install it**, then put these on the living room display:
   - a to-do page with `todo.had_kyle_school` as a whole-page tile;
   - `todo.had_chris_todo` on a page, or as "+ another list".

   The current "To-do" page with the count sensors can then go.

## Done when

The living room display shows Kyle's and Chris's items, not just counts. Ticking one on the display marks it done in the Planner within a few seconds, and the tile updates.
