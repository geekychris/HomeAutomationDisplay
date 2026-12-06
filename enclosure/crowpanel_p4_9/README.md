# Wall case for the 9" CrowPanel Advanced ESP32-P4

Two printed parts, held together by four M3 screws that pass through the
board's own mounting holes. The full guide (screws, printing, assembly,
mounting, changing the design) is [docs/enclosure.md](../../docs/enclosure.md).

| File | What it is |
|---|---|
| `case_front_shell.stl` | Front shell: a lip that frames the glass, side walls with port cut-outs, four screw bosses |
| `case_back_plate.stl` | Back plate: four standoffs that press on the board, counterbored screw holes, two keyhole slots for wall screws |
| `crowpanel_p4_9_wall_case.step` | Both parts, for other CAD tools |
| `crowpanel_p4_9_wall_case.sc` | The SolidCraft design (parametric). It includes Elecrow's model of the board as a reference, which is why it is 12 MB |

## Size

- Outside: 228.7 × 136.5 × 24.8 mm. The shell is 20.8 mm deep and the back plate is 4 mm thick.
- Visible window: 205.7 × 121.5 mm. The lip covers 2.5 mm of the glass border on each side and none of the active area.

## The board, from Elecrow's STEP model

All of these come from the STEP model in Elecrow's CrowPanel P4 repository.

- PCB: 222.7 × 130.5 × 1.6 mm, with 4 × Ø3.2 holes at ±108.35, ±62.25 (3 mm in from each edge).
- Cover glass: 210.7 × 126.5 × 1.5 mm, in front of the PCB. The active area is 196.6 × 114.2 mm.
- Depth from the front of the glass to the tallest part on the back: 17.3 mm.
- Left edge, seen from the back: 2 × USB-C, a 4-pin connector, a slide switch and two LEDs.
- Right edge, seen from the back: two buttons.

## Parts list

- 4 × M3 × 18 screws. Pan or socket head, up to Ø6 head. They self-tap into the Ø2.5 pilot holes in the shell's bosses.
- 2 × wall screws with heads up to Ø8.5 and shanks up to Ø4, for the keyhole slots. The slots are 80 mm apart.

## Printing

- Print the shell face down, with the lip on the bed. It needs no supports.
- Print the back plate with its flat outer face on the bed (flip it in the slicer). It needs no supports.
- PETG or PLA. Walls 2.5 mm; the corners thin to about 1.9 mm.

## Assembly

1. Lay the board face down in the shell, so the glass sits against the lip.
2. Put the back plate on, with the standoffs over the board's corner holes.
3. Drive the four M3 screws through the plate and the board into the bosses.

## Mounting

The keyhole slots open upward from the board's +Y edge, which is the edge with the 40-pin header. Mount the case with that edge up, or flip the slots in the design. The firmware can rotate the picture to match.

## Not yet tested

- The case has not been printed or test-fitted.
- The TF card slot and the two microphones are covered.
- No camera opening.
