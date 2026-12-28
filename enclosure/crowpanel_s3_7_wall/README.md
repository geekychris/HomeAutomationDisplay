# Wall mount for the 7" CrowPanel (ESP32-S3)

A two-part wall mount for the 7" CrowPanel in Elecrow's acrylic case:

- a wall plate that you screw to the wall;
- a case plate that you screw to the back of the case.

The case plate hooks down onto the wall plate with a 45° cleat. Lift the panel about 10 mm to take it off. Pulled straight out without lifting, the cleats lock.

| Part | Size | File |
|---|---|---|
| Wall plate, with the cleat along its top and two countersunk screw holes | 120 × 88 × 15 mm | `wall7_wall_plate.stl` |
| Case plate, with four slotted M3 holes, the matching cleat and two bottom pads | 150 × 100 × 15.5 mm | `wall7_case_plate.stl` |

`crowpanel_s3_7_wall_mount_all.3mf` holds both parts, laid on their print faces. `crowpanel_s3_7_wall_mount.sc` is the SolidCraft design, with the parts hung together.

![side](wall7_side.png)
![profile](wall7_profile.png)

## Fitting it

1. **Screw the wall plate to the wall,** cleat at the top, pointing away from the wall.
   - It takes two 4 mm countersunk wood screws, 80 mm apart and 33 mm above the plate's bottom edge.
   - Use wall plugs in plasterboard.
   - Check it is level: the cleat runs along the plate's top.
2. **Screw the case to the case plate** with four M3 screws from the back.
   - The heads sit in 6.5 mm counterbores, leaving 2.7 mm of plate under each.
   - M3 × 8 leaves about 5 mm of thread in the case. Check how deep the case's holes are.
3. **Hang it:** hold the panel a little high, set the case plate's cleat over the wall plate's cleat, and let it drop.
   - The two bottom pads rest on the wall plate, so the panel hangs parallel to the wall, 21 mm off it.

## Printing

Both parts print flat, with no supports:
- **the wall plate** on its back, the face that goes against the wall;
- **the case plate** on its front, the face the case sits on.

Each cleat's 45° face is either a 45° overhang (wall plate) or faces up (case plate). Use 3–4 walls and 30 % infill or more: the cleat carries the whole panel.

## Assumptions to check before printing

- **Hole pattern:** 118 mm across and 45 mm up, centre to centre. The holes are slots with 1 mm of sideways travel each way, so 116 to 120 mm across fits. The pattern is assumed to be centred on the case.
- **Screws:** M3 assumed. For M4, use 4.5 mm holes and 8 mm counterbores.
- **Case back:** assumed to be flat where it meets the plate. If it has screw heads or standoffs that stick out, add spacers.
- **Cable:** the USB-C cable drops down behind the case. The plates leave the area below the wall plate open, and there is 15 mm between the case plate and the wall.

## Checks

- **Hung:** the two parts overlap nothing, with the cleats in full contact along the 45° face.
- **Lifted 10 mm:** nothing overlaps, and the panel then pulls straight off.
- **Pulled out 3 mm without lifting:** the cleats overlap (2340 mm³), which means it can't come off that way.
- **Case clearance:** a 215 × 133 × 32 mm stand-in for the case, centred on the holes, overlaps nothing.
- **Not yet printed:** untested.
