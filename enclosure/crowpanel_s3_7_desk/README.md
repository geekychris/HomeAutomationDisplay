# Desk stand for the 7" CrowPanel (ESP32-S3)

A snap-together stand for the 7" CrowPanel in Elecrow's acrylic case. It holds the screen tilted back 45°. The case is screwed to the stand through the four mounting holes in its back.

There are four flat 6 mm parts, each printed flat with no supports:

| Part | Qty | File |
|---|---|---|
| Leg: the side profile, with a lightening window and three slots | 2 | `desk7_leg_x2.stl` |
| Mounting plate: 150 × 70 mm, four slotted M3 holes, two snap tabs at each end | 1 | `desk7_mount_plate.stl` |
| Rear bar: 150 × 20 mm, a snap tab at each end | 1 | `desk7_rear_bar.stl` |

`crowpanel_s3_7_desk_kit_all.3mf` holds all four parts, each laid on its print face. `crowpanel_s3_7_desk_kit.sc` is the SolidCraft design, with the parts in their assembled positions.

![front](desk7_kit_front.png)
![back](desk7_kit_back.png)

## How it goes together

1. **Screw the case to the mounting plate first.** Use four M3 screws from the back of the plate.
   - The heads sit in 6.5 mm counterbores.
   - The case sits on four 9 mm pads on the plate's front.
   - Screw length: 2.7 mm of plate under each counterbore plus a 5.15 mm pad, so M3 × 12 leaves about 4 mm of thread in the case. Check how deep the case's holes are.
2. **Clip the plate and the rear bar between the two legs.**
   - The legs stand upright with their inside faces 150 mm apart.
   - The plate's four tabs go into the slots along the legs' sloped front edges.
   - The rear bar stands on edge across the back feet.

The tabs are the same split arrowheads as the 9" desk kit:
- 10 mm wide, through a 10.3 × 6.3 mm slot;
- 0.55 mm of catch on each side;
- to take a part out, pinch the barbs together and push the tab back through.

The plate's pads hold the case 2 mm in front of the legs' sloped edges, so the case touches only the pads.

## Size and fit

- **Assembled:** 175 mm across the clip tips, 130 mm deep, 87 mm high.
- **With the case:** the screen's top edge is about 127 mm above the desk, and its lowest corner about 10 mm above it.
- **Stability:** about 7–8 N pressed at the top edge of the screen tips it backwards, assuming 0.4 kg for panel and case. That is a rough estimate, not a measurement. Rubber feet under the leg corners help.
- **Material:** about 136 cm³ in all.
- **Print settings:**
  - Print the plate and the bar in PETG if you can, with at least 4 walls; the snap halves bend near PLA's limit.
  - Print the legs with 3 walls and 20 % infill.

## Assumptions to check before printing

- **Hole pattern:** 118 mm across and 45 mm up, centre to centre. The holes are slots with 1 mm of sideways travel each way, so 116 to 120 mm across fits. The pattern is assumed to be centred on the case.
- **Screws:** M3 assumed. For M4, change the holes to 4.5 mm with 8 mm counterbores in the design.
- **Case size:** 215 × 133 × 32 mm, from a retailer listing. A stand-in box this size, set on the pads, overlaps nothing in the design.
- **Cable:** the USB-C exit wasn't known. The cable can run down behind the plate, between the legs.

## Checks

- **Parts overlap:** none, assembled (`inspect.interference`).
- **Case clearance:** the stand-in case overlaps nothing and its lowest point is 9.9 mm above the desk.
- **Holes:** 118 mm apart across (slot centres) and 45 mm apart up the slope, square to the plate.
- **Not yet printed:** the clip fit and the screw fit are untested.
