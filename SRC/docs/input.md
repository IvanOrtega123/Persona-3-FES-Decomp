# Controller input (`engine/input`, `platform/windows/input`)

How a host controller or keyboard becomes the DualShock 2 that the game reads.

```
XInput pad / keyboard (platform/windows/input, WindowsInput)
        |  input::HostInputState (positions, [-1, 1] sticks with +y down, [0, 1] triggers, keys)
        v
input::mapToDualShock2 (engine/input, no platform code)
        |  input::Ds2Report (libpad button bits, stick bytes, 12 pressure bytes)
        v
p3fes-run copies it into iop::PadInput once per guest vblank
        |
        v
iop::PadManager writes the pad_data_new record into the game's pad area (docs/iop-hle.md, "Pad")
```

The game never talks to the controller: it reads the record the IOP pad manager last wrote
(docs/iop-hle.md). Input reaches the game at the next vblank after it changes.

## Default layout

| DualShock 2 | Gamepad (Xbox labels) | Keyboard |
|---|---|---|
| Cross / Circle / Square / Triangle | A / B / X / Y (by position) | K / L / J / I |
| L1 / R1 | LB / RB | Q / E |
| L2 / R2 | LT / RT (pressed from 25 %, analog pressure) | 1 / 3 |
| L3 / R3 | left / right stick click | Z / C |
| Start / Select | Menu / View | Enter / Backspace |
| D-pad | D-pad | arrow keys |
| Left stick | left stick | W / A / S / D |
| Right stick | right stick | none |

* Gamepad and keyboard work together; a held W/A/S/D key overrides the gamepad's left stick on
  that axis.
* Sticks have a radial deadzone of 0.2; each axis is clamped on its own afterwards so a stick in a
  corner reaches both ends, as a DualShock 2's square-ish gate does.
* Pressure: digital buttons report 0xFF when held; L2/R2 from a gamepad report the trigger depth.
* Keys count only while a window of p3fes-run has the focus.
* **Decision:** face buttons map by position (A = Cross, B = Circle), as PCSX2 and most PS2-on-PC
  setups do. Which button the game uses to confirm is not checked here; the mapping is in
  `Ds2Mapping` and can be changed there.

Controllers: any XInput device (Xbox pads, most PC pads). DualSense / DualShock 4 work through
Steam Input or DS4Windows, not directly (no SDL or raw HID backend yet; **Unknown** whether the
owner needs one). The first connected XInput controller is used; a new one is looked for once a
second while none is connected. Vibration is not modelled (the pad reports no actuators; see
docs/iop-hle.md).

## Playing in the live window

```
p3fes-run <main.elf> --symbols config/symbol_addrs_sles55354.txt --disc <P3FES-Extracted>/disc
          --bindings sles55354 --memcard <folder> --max 100000000000 --window --audio-live
```

With `--window`, p3fes-run polls the controller at every vblank and holds the run to real time
(50 vblanks per second, PAL). When the host is slower than real time the game simply runs slower;
it never rushes to catch up. `--no-pace` removes the limit. **Hold Tab** in the window to
fast-forward: no pacing while it is held and only every 4th frame is shown (the game itself runs
every frame; logos, movies and loading pass at whatever speed the host reaches). Releasing Tab
returns to real time from that moment. The log has a `window: fast-forward on/off` line per change
and `boot-run.json` → `input.fast_forward_changes` counts them. Tab is not part of the pad layout. `boot-run.json` → `input` records the
controller and how often the buttons changed; the log has a `pad:` line per change (first 10,000).

## Pad scripts (`--pad-script <file>`)

Repeatable presses for tests and research runs, with or without a window. One press per line,
`<first vblank> <last vblank> <button>[+<button>...]`, inclusive, `#` comments. Buttons: select l3
r3 start up right down left l2 r2 l1 r1 triangle circle cross square. Script presses add to the
live controller's.

**Observed (2026-12-08, SLES-55354, GPU renderer):** with Start held at vblanks 1900-1910 and
2000-2010 the opening movie gives way to the title screen ("PRESS ANY BUTTON") by 12.39G
instructions; without input the movie was still playing at 13.9G. Start at vblank 2100 on the title
screen makes the game play a menu sound effect through the Standard Kit SE sequencer, which stops
the run: sound effects are not implemented yet ("audio deferred", docs/sound-replacement.md).

Tests: `engine/input/tests/test_dualshock2.cpp` (button, trigger, stick and keyboard mapping,
deadzone, button names, script parsing and errors).

## New Game path (observed 2026-12-08, fd52efc, no bypass)

A pad script drives a boot from the title through New Game into the first free-roam scene with no
stop: Start (skip movie, twice), Start on "PRESS ANY BUTTON", Cross on **The Journey**, Down + Cross
on **NEW GAME**, Cross through the FES intro text, Down + Cross for **No** at "Transfer your data?",
Cross for Normal and the following text, the opening movie, name entry, "Proceed? Yes", the dorm
scene (4/7 Late Night), the next morning, and Gekkoukan "1st Floor, Main Lobby" (4/7 Early
Morning) from about vblank 37,000 (218G).

The script (kept outside the repository as UserData/pad-new-game.txt):

- `1900`/`2000`/`2100 start`, `2300 cross`, `2500 down`, `2560 cross`.
- Cross every 100 vblanks from `3400` to `5800`, then `5860 down`, `5900 cross`.
- Cross every 100 vblanks from `6000` to `21600`. During name entry Cross types the letter under the
  cursor and a full 8-letter last name moves on to the first name.
- `21800 21830 start`. Start must be **held** (30 vblanks here): a 6-vblank Start press was not
  taken on the name screen (Observed; the reason is unknown). Then `21900 cross` confirms, and Cross
  every 100 vblanks to the lobby.

**Measured:** 236G (40,011 vblanks, 800 s of game time) took 1,587 s headless: the 3D scenes run at
about half real speed. Before the dorm scene the boot is faster than real time.
**Observed:** visual glitches on the load-data screen (garbled row headers), the name-entry
keyboard (striped lines) and one fade at ~22,200 vblanks. Not investigated yet.
