# Desk stand for the 9" CrowPanel audio case

A snap-together stand that holds the unchanged
[audio case](../crowpanel_p4_9_audio/README.md) on a table, with the screen tilted
back 45°. It is five flat 6 mm parts, each printed flat with no supports:

| Part | Qty | File |
|---|---|---|
| Leg: the side profile, with a lightening window and three slots | 2 | `desk_leg_x2.stl` |
| Cross bar: 170 × 20 × 6 mm, with a snap tab at each end | 3 | `desk_bar_x3.stl` |

`crowpanel_p4_9_desk_kit_all.3mf` holds all five parts. Run the slicer's
*Arrange*, because they load on top of each other. `crowpanel_p4_9_desk_kit.sc`
is the SolidCraft design, with the parts in their assembled positions.

![front](desk_kit_front.png)
![back](desk_kit_back.png)

## How it goes together

The two legs stand upright, 170 mm apart, inside face to inside face. The three
identical bars clip between them:

- **two bars** under the sloped back edge, 25 mm and 90 mm up the slope;
- **one bar** standing on edge across the rear feet.

Each bar end is an arrowhead tab, 10 mm wide and split down the middle. Push it
through the leg's 10.3 × 6.3 mm slot. The two halves squeeze together, then
spring out, and the barbs catch on the outside of the leg: 0.55 mm of catch on
each side. The bar's full 20 mm width bears against the inside of the leg.

To take it apart, pinch the two barbs together and push the tab back through.

![clip](desk_kit_clip.png)

The case rests:
- with its back on the legs' sloped edges;
- with its bottom edge on the legs' seats;
- behind the 5 mm lips at the front of each leg.

The lip sits below the speaker grilles. The bars sit 3 mm below the case's
back, so they never touch it.

## Size and material

- **Assembled:** 195 mm across the clip tips, 160.8 mm deep, 87.8 mm high.
- **Material:** 114 cm³ in all, roughly 90–120 g of filament, since thin parts are mostly walls.
- **Biggest part:** the leg, which lies flat on about 161 × 88 mm.
- **Overhang:** the case is 252.7 mm wide, so it overhangs the legs by about
  35 mm on each side.
- **Cable:** the USB-C exit and the cable groove are on the viewer's left, at
  X ≈ 118 mm. That's outside the legs, so the cable drops straight down.

**Print the bars in PETG if you can.** The snap halves bend about 1.5–2 % when
they pass through, which is near PLA's limit. In PLA they work, but they may
crack if taken apart often.
- Print the bars with 100 % infill or at least 4 walls.
- Print the legs with 3 walls and 20 % infill.
- If the clips are tight, check the slicer's horizontal expansion before filing
  anything.

## Checks

- **Fit of the parts:** no overlaps between any two parts, assembled
  (`inspect.interference`).
- **Fit with the case:** the real audio case design was placed at 45° on the
  stand, and nothing overlaps.
  - The vendor board model draws the LCD and touch flex tails ("LCD-9CUN (2)",
    "TP-9CUN (2)") flat, sticking outside the case, so they were excluded.
  - On the real panel they fold inside.
- **Slots:** every slot corner is at least 3 mm from a leg edge and from the
  lightening window. The design script checks this.
- **Stability:**
  - The screen's top edge sits about 26 mm behind the back of the slope, so the
    feet run back to Y 140.
  - A press near the top of the screen needs about 8 N to tip it, assuming
    0.9 kg for the panel and case.
  - Rubber feet under the four leg corners help.
- **Not yet printed:** the clip fit and the feel of the snap are untested.

## Geometry

The side profile, with Y pointing back from the viewer and Z up:

- The case's back-bottom corner sits at C = (0, 10).
- **Back edge:** runs from C along up = (sin 45°, cos 45°) for 110 mm.
- **Seat:** runs from C along fwd = (−cos 45°, sin 45°). It is 25.8 mm for the
  case plus 0.6 mm clearance, then a 3 × 5 mm lip.
- **Rear foot:** 20 mm high at Y 140. A strut runs from it to 18 mm below the
  top of the back edge.
- **Slots:**
  - the two back-bar slots are 3–9.3 mm below the slope line;
  - the rear-bar slot is at Y 128–134.3 and Z 4.85–15.15.

Every part prints flat, so a different tilt costs nothing to print. Rebuild the leg profile for it, and re-check how far back the
feet must reach.
