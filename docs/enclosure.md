# Wall case for the 9" CrowPanel

A 3D-printed case that hangs the 9" Elecrow CrowPanel Advanced ESP32-P4
(build `crowpanel_p4_9`) flat on a wall. The files are in
[enclosure/crowpanel_p4_9/](../enclosure/crowpanel_p4_9/).

> **Status:** designed from Elecrow's STEP model of the board and checked in
> CAD, but **not yet printed or test-fitted**. Print one and check the fit
> before printing in a nice filament.

Other mounts, each with its own README, STL files and SolidCraft design:

- [Desk stand for the 9" audio case](../enclosure/crowpanel_p4_9_desk/README.md):
  five flat parts that clip together, screen tilted back 45°.
- [Wall mount for the 7" CrowPanel](../enclosure/crowpanel_s3_7_wall/README.md)
  in Elecrow's acrylic case: a wall plate and a case plate that hook
  together on a 45° cleat.
- [Desk stand for the 7" CrowPanel](../enclosure/crowpanel_s3_7_desk/README.md):
  four flat parts that snap together, screen tilted back 45°.

## The parts

The case is two printed parts held together by four M3 screws. The screws
pass through the board's own corner holes, so the board is clamped between
the parts and needs no glue or clips.

| Part | What it does |
|---|---|
| **Front shell** | A 2.5 mm lip frames the glass and covers its black border, but none of the picture. The side walls have cut-outs for the ports and buttons. Four bosses inside take the screws. |
| **Back plate** | A 4 mm plate. Four standoffs press the board into the shell, and the screws sit in counterbored holes. Two keyhole slots hang it on the wall. |

| File | Use it for |
|---|---|
| `case_front_shell.stl` | Printing the shell |
| `case_back_plate.stl` | Printing the back plate |
| `crowpanel_p4_9_wall_case.step` | Both parts, for editing in another CAD tool |
| `crowpanel_p4_9_wall_case.sc` | The parametric SolidCraft design. It includes Elecrow's model of the board as a reference, which is why it is 12 MB |

## Size

- Outside: **228.7 × 136.5 × 24.8 mm**. The shell is 20.8 mm deep and the back plate adds 4 mm.
- Window: **205.7 × 121.5 mm**. The screen's active area is 196.6 × 114.2 mm, so the lip never covers the picture.
- The case is 3 mm larger than the board on each side. It stands 24.8 mm off the wall.

## Openings

Seen from the back, with the 40-pin header edge at the top:

| Edge | Openings |
|---|---|
| Left | 2 × USB-C (12 × 7 mm), the 4-pin connector (14 × 11 mm), the slide switch (11 × 7 mm), the status LEDs (4 × 3 mm) |
| Right | 2 × buttons (5 × 5 mm), so you can press them with a pen or a pin |

Power comes in through one of the USB-C ports, so the cable leaves the
side of the case. Covered: the TF card slot, the two microphones and the
camera connector.

## What to buy

| Qty | Part | Notes |
|---|---|---|
| 4 | **M3 × 18 mm** screws, pan or socket head | Head up to Ø6 mm. Self-tapping screws for plastic, or ordinary machine screws: either cuts its own thread in the Ø2.5 mm pilot holes. 16 mm also works, with a bit less grip; anything over 20 mm may come through the front. |
| 2 | Wall screws | Shank 3.5-4 mm (M4, or #6-#8 wood screws). Pan or round head **7-8.5 mm** across, not countersunk. Wall plugs if it's drywall. |
| 1 | USB-C cable and a 5 V supply | A right-angle plug sits closest to the wall. |

The 18 mm length comes from the stack-up. The head sits 3 mm down in its
counterbore, and the screw then crosses 1 mm of plate, the 10 mm standoff
and the 1.6 mm board. That leaves about 5 mm of thread in the boss, with the
tip still about 2 mm behind the front lip.

## Printing

- PETG is best, because it handles the screen's warmth better. PLA is fine
  for a first test-fit.
- **Shell:** face down, with the lip on the bed. Small bridges over the
  port cut-outs; it should need no supports.
- **Back plate:** flip it in the slicer so its flat outer face is on the
  bed, with the standoffs pointing up. It needs no supports.
- 0.2 mm layers, 3 perimeters and 20-30 % infill are plenty. Walls are
  2.5 mm, thinning to about 1.9 mm at the outside corners.

## Assembly

1. Flash and test the board first. The USB ports stay reachable once it's
   in the case, but it's easier to fix problems on the bench.
2. Lay the shell face down on a soft cloth and put the board in it, glass
   first, so the glass sits against the lip. The ports line up with their
   cut-outs.
3. Put the back plate on, with the standoffs over the board's four corner
   holes.
4. Drive the four M3 screws until they're snug. The bosses are only 5 mm
   across, so don't overtighten.

## Mounting

1. Put the two wall screws in **80 mm apart**, level, and leave the heads
   standing 3-4 mm off the wall.
2. Hang the case so the screw heads go through the round ends of the
   keyholes, then slide it down onto the slots.

The slots assume the board's +Y edge is at the top. That's the edge with
the 40-pin header. If the picture comes out upside down, or you want to hang
it the other way up, rotate the display picture in the firmware, or flip the
slots in the design.

## Changing the design

Open the `.sc` file in SolidCraft. The main sizes are parameters:

| Parameter | Value | What it sets |
|---|---|---|
| `clr` | 0.5 mm | Clearance between the board and the shell's inside |
| `wall` | 2.5 mm | Side wall thickness |
| `overlap` | 2.5 mm | How far the lip covers the glass border |
| `plate_t` | 4 mm | Back plate thickness |
| `corner_r` | 4 mm | Outside corner radius |

Change them, then export the two bodies again as STL. If your first print is
tight, raise `clr` to 0.7.

## Known gaps

- Not printed or test-fitted yet.
- The board model's camera module (`AS-AG638`) overlaps the bottom wall.
  If a camera is fitted to your board, cut a slot for it.
- There's no channel in the back plate for a cable that leaves the board
  from behind.
- There are no vents. The P4 runs warm, but the side cut-outs give some airflow.
