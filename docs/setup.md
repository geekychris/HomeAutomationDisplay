# Setting up a display from Home Assistant

Everything about a display is set in the Display Hub's admin page, inside
Home Assistant. Nothing is set on the display itself except its WiFi.

The pictures here come from the hub's mock house (`make hub`) and a 9"
CrowPanel, so the names are made up.

## 1. Open the admin page

Install the **Display Hub** add-on ([install.md](install.md#1-the-hub)),
start it and turn on **Show in sidebar**. Then open **Displays** in Home
Assistant's sidebar.

## 2. Pick the display and give it tiles

![The admin page with a display picked](images/admin-display.png)

- **Displays** (left) lists every display that has found the hub. A green
  dot means it is connected. **Identify** makes the panel show its id, so
  you can tell which is which.
- **Layout** (middle) holds the display's pages. Name each page, and use
  the arrows and crosses to move or remove tiles.
- **The house** (right) lists your Home Assistant entities by device or room,
  with search and type filters. **+ Add** puts a tile on the page chosen
  in "Add puts tiles on".
- **Save to display** sends the layout. The panel changes at once.

## 3. Screen & sound: the Glance screen and the Recent page

Open **Screen & sound** under the display's pages:

![Screen & sound, with the Glance screen and the Recent page turned on](images/admin-screen-and-sound.png)

- **Brightness, dimming, night level, light sensor and motion**: how the
  screen dims and wakes ([alerts.md](alerts.md)).
- **Glance screen**: a dashboard of readings and what is on, shown when
  nobody is using the display. Choose to group it by room or by type of
  sensor, how many seconds a page stays up, and how long untouched before
  it comes back. [More on the glance screen](glance.md).
- **Recent page**: a page of the tiles used most on this display. Give it
  a name, a place among the pages (first, after a page, or last) and a
  size (a screenful, or 4, 6, 8 or 12 tiles). "On it now" lists what it
  shows; **Start over** forgets what it has learned.
  [More on the Recent page](recent.md).

Press **Save screen & sound**. The display updates at once.

What the display shows:

| Glance screen | Recent page |
|---|---|
| ![The glance screen](images/panel-glance.png) | ![The Recent page](images/panel-recent.png) |

Tap the glance screen anywhere but a reading to go to the tiles. The list
button in the top bar brings it back. The `10s` button changes how fast
its pages turn.

The Recent page fills as people use the display. A tile you tap joins it
after 2 minutes without taps, so nothing moves under your finger.

## 4. Signs

The admin page's **Signs** section (left column) puts a big notice on the
displays, such as ON AIR or DO NOT DISTURB:

![The Signs section of the admin page](images/admin-signs.png)

Pick a ready-made sign (or write your own), how long it stays, and
**which display**: every display, or one of them. Then **Show sign**.
**Ready-made signs** below changes the list the displays offer.

On a display, a **Signs** tile opens the same list. **Put one up on**
chooses between every display and just this one:

| A Signs tile | Choosing where the sign goes |
|---|---|
| ![A page with a Signs tile](images/panel-today.png) | ![The display's Signs screen](images/panel-signs.png) |

More in [messages.md](messages.md#signs), and for automations,
[sending.md](sending.md).
