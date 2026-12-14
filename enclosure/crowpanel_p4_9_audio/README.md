# Wall case with speaker chambers for the 9" CrowPanel

A second case for the 9" Elecrow CrowPanel Advanced ESP32-P4, built around
the two 20 × 30 mm speakers. A chin below the screen holds each speaker in
a sealed chamber, firing forward through a grille. Glued flat to the back of
the board, the speakers' front and rear sound cancel each other out, which
makes them sound thin. In a sealed box they sound fuller and clearer.

> **Status:** designed in SolidCraft around Elecrow's model of the board,
> with every stage checked by volume. **Not printed or test-fitted yet.**

![Front](front.png) ![Back](back.png)

(The front view renders upside down: the chin is at the bottom of the
case, and the USB side is on the left. The thin strips and the small block
sticking out are parts of Elecrow's board model, not of the case.)

**Orientation.** Elecrow's model of the board was the wrong way up for
this case, so the board is turned 180° in the design. As you face the
screen, the chin is at the bottom, the USB-C ports, LED and switch are on
the left edge, and the buttons are on the right.

## Files

| File | Use it for |
|---|---|
| `audio_case_front.stl` | Printing the front shell (screen frame, chin, chambers) |
| `audio_case_back.stl` | Printing the back plate |
| `speaker_clamp.stl` | Printing the speaker clamps (print two) |
| `usb_plug.stl` | Printing plugs for the USB-C openings (print one or two) |
| `Front.3mf` | The front shell again, as 3MF |
| `crowpanel_p4_9_audio_case.step` | All the parts, for other CAD tools |
| `crowpanel_p4_9_audio_case.sc` | The parametric SolidCraft design. It includes Elecrow's board model as a reference |

## Size

**252.7 × 176.5 × 25.8 mm**: the shell is 20.8 mm deep and the back plate
5 mm. That's 24 mm wider and 40 mm taller than the first case. The extra
height is the chin; the extra width is a 12 mm bay each side, where the
left one makes room for USB-C plugs.

## Sound

- **Two sealed chambers** in the chin, each 56 × 32 × 18 mm inside
  (about 33 cm³), with 2 mm walls.
- **Speakers:** each one sits in a 30.6 × 20.6 mm seat against the front
  face, cone forward. A clamp holds it there (see below).
- **Grilles:** seven 24 × 1.6 mm slots in front of each speaker.
- **Sealing:** the back plate closes the chambers. Put a strip of thin
  foam tape (1-2 mm) on each chamber's rim so they seal.
- **Speaker leads:** each comes out through a 4 mm U-shaped slot in its
  chamber's top wall. The slot is open at the back edge, so the lead drops
  in from behind with its plug still on. The back plate closes the top of
  the U. Seal the slot round the wires with hot glue or Blu-Tack: a leak
  costs bass.

![The lead slot in the right chamber's top wall](cable_slot.png)

### Speaker clamps

The seat's rim is only 2.5 mm high, so on its own it doesn't hold the
speaker. Each speaker is held by a clamp: a 46 × 24 × 2 mm frame that lies
across the speaker's back and is screwed to two bosses beside the seat.

![The bosses beside the right seat, with the clamp left off](clamp_bosses.png)

- **Bosses:** two in each chamber, 20 mm either side of the speaker's
  centre, 5 mm across, with a 1.6 mm pilot hole for an M2 self-tapping
  screw.
- **Pressure:** the bosses stop 0.3 mm below the back of the speaker, so
  tightening the screws presses the clamp onto the speaker (`clip_sq`).
- **The back stays open:** a 22 × 12 mm window in the clamp leaves the
  middle of the speaker's back free, and the frame presses only on its
  4 mm rim.
- **Speaker thickness:** the design assumes 5 mm (`spk_t`).
  **Measure your speakers before printing.** Set `spk_t` to the
  thickness, and the bosses and clamp follow. If a speaker still moves, put
  a layer of foam tape between it and the clamp.

With the board the right way up, its speaker connectors (2.0 mm) are near
the **top right** corner as you face the screen, about 150 mm above the
chambers. The 70 mm leads don't reach, so both need extending:

- **The right speaker:** about 10 cm more.
- **The left speaker:** about 25 cm more, running across the back of the
  board.

Splice wires on, or use 2.0 mm (PH2.0) extension leads. Check the lengths
against your board first.

Firmware 0.11.2 caps the 9"'s amplifiers at 42 % output. Above that they
upset the touch screen and backlight. The chambers make that level sound
louder and fuller than the bare speakers did.

## Power and USB

Both USB-C ports (on the board's left edge, as you face the screen) are in
the left bay, 12 mm in from the case wall. There are two ways to bring
power in.

**Through the back (tidy on a wall).**
1. Use a right-angle USB-C cable, or a 90° USB-C adapter, whose cable
   points backwards (towards the wall).
2. It comes out through the 12 × 40 mm opening in the back plate.
3. Lay it in the 8 × 3 mm groove on the back plate's outside, which runs
   to the bottom edge.

The case sits flat on the wall, and the cable leaves from underneath.

**Out of the side.** The left wall has an open 14 × 9 mm opening in front
of each USB-C port.
- A straight USB-C cable plugs in from the side. Its plug has to reach
  12 mm in, so use one with a slim plug body (12 × 6.5 mm or smaller).
- **Plugs:** cover an opening you're not using with a printed plug
  (`usb_plug.stl`). It's a 16.5 × 13 mm cap with a stem that pushes into the
  opening, 0.15 mm smaller all round (`plug_clr`). Pull it out by its edge
  when you need the port. If it's loose, add a turn of tape round the stem;
  if it's tight, sand the stem.

Updates normally go over Wi-Fi, so the second port is only needed for
recovery. It can also be reached through the back opening, by taking the
case off the wall.

## Other openings

- **Left wall:** the status LED (4 × 3 mm) and the slide switch (11 × 7 mm).
  The switch is 12 mm in; push it with a pen.
- **Right wall:** two 3 mm pin holes for the board's buttons.

## What to buy

| Qty | Part | Notes |
|---|---|---|
| 4 | M3 × 18 mm screws | Through the back plate's standoffs and the board's corner holes, into the shell's bosses. Same as the first case. |
| 3 | M3 × 10 mm screws | The chin: they pull the back plate tight against the chambers |
| 4 | M2 × 5 or 6 mm self-tapping screws (pan head) | The speaker clamps, two each |
| 1 | Thin foam tape, about 3 mm wide | To seal the chambers' rims against the back plate |
| 1 | Right-angle USB-C cable or 90° adapter | For power through the back |
| - | Wire, or PH2.0 extension leads | About 10 cm for the right speaker and 25 cm for the left |
| 2 | Wall screws | 80 mm apart, heads 7-8.5 mm across, standing 3-4 mm off the wall |

## Printing

- **Material:** PETG, or PLA for a test fit.
- **Shell:** print it face down, with the screen lip and grilles on the
  bed. The grille slots print cleanly that way; it needs no supports.
- **Back plate:** print it with the flat outside face on the bed and the
  standoffs up.
- **Speaker clamps:** two copies of `speaker_clamp.stl`, flat on the bed.
- **USB plugs:** `usb_plug.stl` comes out lying on its side. Turn it so
  the cap is flat on the bed and the stem points up.
- **Settings:** 0.2 mm layers, 3 perimeters, 20-30 % infill. For the
  chambers, more perimeters (4) make stiffer, quieter walls.

## Assembly

1. **Speakers:** put each in its seat, cone towards the grille. Lay a
   clamp across its back and screw it down with two M2 screws until the
   speaker no longer moves. Don't overtighten: the bosses strip easily.
   Lay each lead in its chamber's slot, and seal the slot.
2. **Foam tape:** put it on the chamber rims.
3. **Board:** lay it in the shell, glass first. Connect the speakers. Plug
   in the power cable now if it goes through the back.
4. **Back plate:** put it on, with the cable through the opening and into
   the groove. Fit the four M3 × 18 mm screws through the standoffs, then
   the three M3 × 10 mm in the chin. Tighten them evenly.

## Changing it

The main sizes are SolidCraft parameters:

| Parameter | Value | |
|---|---|---|
| `chin` | 40 mm | Height of the chin under the screen |
| `bay` | 12 mm | Extra width each side (the USB-C bay on the left) |
| `spk_x` | 75 mm | Each chamber's distance from the centre |
| `ch_w`, `ch_h` | 56, 32 mm | Chamber inside size (depth follows the case) |
| `spk_w`, `spk_h` | 30, 20 mm | The speaker. The seat is 0.6 mm larger |
| `spk_t` | 5 mm | The speaker's thickness: the clamp sits on its back |
| `clip_t`, `clip_bx`, `clip_sq` | 2, 20, 0.3 mm | Clamp thickness, screw distance from the speaker's centre, how hard it presses |
| `plug_clr` | 0.15 mm | Gap each side between a USB plug's stem and its opening |
| `clr`, `wall`, `plate_t`, `corner_r` | 0.5, 2.5, 5, 4 mm | Fit, walls, back plate, corners |

Change them, then export `Front`, `Back`, `ClampR` and `PlugUSB1` again as
STL.

## Known gaps

- **Not printed or test-fitted.**
- **Both speakers need longer leads.** See "Sound" above.
- **A part of Elecrow's model hangs off the board's top edge.** It's a
  block about 12 × 25 × 11 mm at the middle of the top edge
  (`AS-AG638A32M1-25`), and in the model it now sticks out through the top
  of the case. If your board has something there, the case needs an
  opening for it.
- **The speakers' thickness is assumed** (5 mm). See "Speaker clamps".
- **No vents.** The P4 runs warm. The left bay and the back opening give a
  little airflow.
