# Sequencer fields in RAM: accent, slide, swing, scale, note length, tempo

Where Machinedrum UW OS 1.63 and Monomachine OS 1.32b keep the pattern fields beyond trigs and
locks, how each was found and checked, and what SysEx does for a track's machine, the kit and the
tempo. `md::RamBridge` (`source/elektron/md/mdLib/mdrambridge.*`) reads and writes everything listed
here as mapped.

Addresses are 68k bus addresses. Offsets are into the pattern records the bridge already used:

- MD pattern n: steps 1-32 in the record at `0x1272c0 + n * 0x896`; steps 33-64 in the second record
  at `0x180000 + n * 0x90c`.
- MM pattern n: one record at `0x116ae4 + n * 0x1978`, laid out as its decoded SysEx dump.

Step masks are big-endian, with bit s for step s + 1. The MD splits each mask into a 32-bit word for
steps 1-32 and one for steps 33-64; the MM keeps one 64-bit word.

## How they were found and checked

1. A research build of the emulator ran each firmware headless. It pressed keys on the emulated
   front panel and saved RAM before and after each press, and diffing the saves named the bytes.
   For the MD's scale setup, starting states were written into RAM and the panel's results diffed.
2. `mdRamBridgeFirmwareTest` makes every change twice, once on the panel and once through the
   bridge's queue, and requires the pattern bytes to match exactly:
   - MD: accent, slide and swing (pattern-wide masks, ALL switches, per-track masks, steps on page 3)
     and both amounts;
   - MD: every scale setup step (16 to 32 to 48 to 64, a copy blocked by a trig, a step down, the
     wrap from 64 to 16), and the panel's whole swing and accent ranges against `mdSwingRaw()` and
     `mdAccentValue()`;
   - MM: slide, swing and its amount, an off trig, an amp-only trig and a changed note.
3. Audio checks in the same test:
   - MD: an accented step at full amount peaks at 0.58 against 0.20 for the plain step, and at
     amount 0 they match.
   - Both machines: at 80% swing a swung step starts 0.58-0.63 of a step later than at 50%.
   - MM: with HOLD at full, a note still sounds two steps later (0.045 against 0.059 held). With an
     off trig it falls to 0.005.
4. `mdRamBridgeTest` checks the addresses, the MD scale rule and the edit kinds on a plain byte
   array.

## Machinedrum UW 1.63

| Field | Where | Values |
|---|---|---|
| Accent, slide, swing, pattern-wide (ALL) | record +0x80, +0x84, +0x88; second record +0x40, +0x44, +0x48 | masks |
| ALL switches | `0x16bdc0 + n * 0xcc`, +0x0, +0x4, +0x8 | 32-bit, 1 = play the pattern-wide mask |
| Accent, slide, swing per track | same entry +0x0c, +0x4c, +0x8c (16 tracks x 4 bytes); second record +0x84c, +0x88c, +0x8cc | masks |
| Swing amount | record +0x8c | 32-bit, (percent - 50) x 16384 / 50 rounded: 51% 0x148, 52% 0x28f, 80% 0x2666 |
| Accent amount | record +0x90 | 0-127; the panel's levels 0-15 are stored as level x 127 / 15 rounded (8, 17, 25, ... 127) |
| Length | record +0x91 | steps |
| Tempo multiplier | record +0x92 | 0 1x, 1 2x, 2 3/4x, 3 3/2x |
| Scale | record +0x93 | 0-3 for 16, 32, 48, 64 steps |
| Tempo | internal SRAM `0x0100150e` | 16-bit, bpm x 24, the tempo the sequencer runs at |

- The per-track entries at `0x16bdc0` lie outside both pattern records, so `readPatternBytes()` now
  returns the record, the second record and then this entry.
- The panel: FUNCTION + BANK B opens accent, + BANK C swing, + BANK D slide.
  - A trig key flips a step on the page shown: in the pattern-wide mask while ALL shows, otherwise
    in the current track's. FUNCTION + trig selects the track.
  - Right turns ALL off and Left turns it on. Up and Down change the amount.
  - Factory patterns have ALL on for all three, and swing on every second step.
- Tempo has two other copies. `0x112170` is the global setting (writing it alone changes nothing
  that plays); the other is at SRAM `0x01001f3a`. SysEx SET TEMPO updates all three.

### The scale setup (FUNCTION + SCALE)

Changing the scale field always sets the length to (scale + 1) x 16. A smaller scale changes no
other data. A larger one may fill the new page, depending on the new scale:

| New scale | Filled when no track has a trig on | Copy |
|---|---|---|
| 32 | steps 17-64 | steps 1-16 to 17-32 |
| 48 | steps 33-64 | steps 1-16 to 33-48; also clears the mask bits of steps 49-64 (not their lock cells) |
| 64 | steps 49-64 | steps 17-32 to 49-64 |

The copy covers trigs, pattern-wide and per-track accent, slide and swing, and the lock cells of all
64 rows, used or not; the lock masks stay. Pressing Up wraps from 64 to 16 without copying. Pressing
Down wraps from 16 to 64 and applies only the rule for 64. `setScale()` steps up a page at a time,
as pressing Up does. Anything that adds pages to an MD pattern should go through it to match the
firmware.

## Monomachine 1.32b

There is no accent. Slide and swing are trig blocks, set per track.

| Field | Where | Values |
|---|---|---|
| Trig blocks | record + b x 0x30, 6 tracks x 64-bit each | see below |
| Swing amount | +0x270 | 32-bit, percent - 50 (0-30), shared by every track and the MIDI side |
| Notes | +0x2a4 | track x 64 + step, 0xff = none |
| Length | +0x424 | steps |
| Tempo multiplier | +0x425 | 0 1x, 1 2x |
| Tempo | main RAM `0x2bda84` | 16-bit, bpm x 24, the tempo the sequencer runs at |
| MIDI notes (not mapped) | count +0x552 (16-bit), list +0x14d8 (400 x 16-bit) | note x 512 + step (step 0-based) |
| Chord notes (not mapped) | +0x17f8, 192 x 16 bytes | not seen used |

The trig blocks are at these record offsets: Amp 0x000, Filter 0x030, LFO 0x060, Off 0x090, MIDI on
0x0c0, MIDI off 0x0f0, Note 0x120, Chord 0x150, MIDI note 0x180, Slide 0x1b0, Swing 0x1e0, MIDI slide
0x210, MIDI swing 0x240.

- A trig placed on the panel sets Amp, Filter, LFO and Note, and writes the step's note. TRIG SELECT
  cycles the type placed: full, then amp, filter or LFO alone, which write no note.
- With TRIG SELECT on amp, filter or LFO, the trig key on a full trig clears only that block's bit;
  Note and the note stay. FUNCTION + trig twice makes a trigless trig: the Note bit alone, note 0xff.
  The board counts any of Amp, Filter, LFO and Note as a trig, and shows one without all three
  hollow.
- An off trig (FUNCTION + trig) ends the note before it, and is how the MM sets a note's length.
- Holding a trig and pressing Right changes its note. On a trigless trig or a part placed alone it
  gives the step a note, and nothing else changes: no Note bit is added to a part alone, and the
  trigless trig stays trigless. `setNote()` does the same.
- There is no scale byte. The panel shows the length rounded up to a page, and its scale field sets
  the length to a multiple of 16 without copying anything. The sequencer plays from working copies
  of the length in main RAM (`0x2bda39`, `0x2bda41`, `0x2bda49`, found by the pattern length work).
  `setScale()` writes only the record, so on the pattern being played the change waits until the
  pattern loads again.
- The tempo has a second copy at main `0x2bc2a6`. The stored copy at `0x100002` follows the panel
  but not SysEx SET TEMPO.
- FUNCTION + BANK A is the arpeggiator and FUNCTION + BANK B transpose. Neither is mapped.

## Machine, kit and tempo by SysEx

Writing into RAM is not enough for these. They work through the documented SysEx commands, sent into
the emulated MIDI input. `mdmidiprotocol.h` now builds them (`setTempo`, `loadKit`,
`assignMachine`). The bridge reads the tempo but does not write it.

| Command | MD 1.63 | MM 1.32b |
|---|---|---|
| 0x61 SET TEMPO `hi lo` (bpm x 24, 7 bits each) | Works. A step measured 5184 frames at 127.33 bpm (expected 5195). | Works; the stored copy keeps the old tempo. |
| 0x5B ASSIGN MACHINE | `tt mm uw init`: uw = 1 adds 128 (the UW table). The synthesis page is reset; init = 1 also resets the effects page and keeps routing. | `tt model init`: the synthesis page is always reset; init = 1 resets every page. A byte after it is ignored. |
| Machine id written into the working kit | The id reads back but the sound does not change. | Same. |
| 0x58 LOAD KIT `kk` | Works. | Works. |
| 0x71 SET STATUS 0x02 `kk` (kit) | Works. | Works. |

Evidence, from `testSysexTempo`, `testSysexMachine` and `testSysexKit`:

- Distance between two sounds is the largest of the envelope difference and the log ratios of peak
  and zero crossings.
- MD track 1 changed to GND-NS by ASSIGN MACHINE: distance 4.8, and zero crossings went from about
  125 to about 15,900 a second. Writing the same id into the kit: 0.04, against 0.10 between two plain hits.
- MM track 1 changed to GND-SIN by ASSIGN MACHINE: distance 1.19. Writing the id: 0.17, against 0.12
  between two plain hits.
- Kits:
  - MD: "TRX UW", then "EFM UW" after LOAD KIT, then "E12 UW" after SET STATUS, then "TRX UW" again
    after LOAD KIT.
  - MM: "SUPERWAVES", then "MACHINE", "PULSES" and "SUPERWAVES" by the same commands.

## The saved kits

The working kit is a copy; SAVE KIT (0x59 `kk`) copies it over the saved one, and choosing a pattern with
another kit drops what was not saved.

| | MD 1.63 | MM 1.32b |
|---|---|---|
| Working kit's data | `0x10000a`, 0x460 bytes | `0x100028`, 0x2ba bytes |
| Its number | `0x100008` | `0x100023` |
| Saved kits, one after another | `0x1008ca`, 64 of them | `0x10059c`, 128 of them |
| A pattern's kit number, in its record | `+0x94` | `+0x426` |

- For all 128 factory patterns on both machines the working kit is byte for byte the saved one once
  the pattern has loaded, and still is after playing. An empty MD kit is the exception: it gets the
  name "NEW KIT" as it loads.
- The number and the data change together: within one 16-sample slice at 48 kit changes on each
  machine, stopped and playing.
- `RamBridge::saveKit()` copies the working kit over the saved one between machine slices, once the
  two have been still for 50 ms. It leaves the bytes SAVE KIT leaves there (`testSaveKit`). It is not
  sent as SysEx because that names a kit number, and by the time it arrives a playing machine may
  have loaded another kit, which would then be saved over the first.

## What ASSIGN MACHINE moves, and putting it back

- Without its init flag it resets the track's synthesis page and nothing else, except for three of the
  MD's control machines: CTR-AL also resets where the track's LFO points and can set other tracks' first
  parameter, CTR-8P sets parameters of the track's effects page, and CTR-RE can set the echo time. All
  of it is in the kit together with the new id.
- The old machine by ASSIGN MACHINE, then each parameter by its controller, brings the kit back byte for
  byte: 1452 tries on the MM. On the MD what the control machines moved has to be sent too.
- MD: the LFO settings are at `+0x1ea` in the working kit, 36 bytes a track (track, parameter, two shapes,
  update mode, then its state), set by 0x62 `(track << 3 | setting) value`. The master effects are at
  `+0x42a`, eight bytes each: gate box (0x5E `param value`), rhythm echo (0x5D), EQ (0x5F), dynamics (0x60).
- Putting CTR-AL or CTR-8P back on a track moves what it controls again, so the board compares the kit
  afterwards and sends what still differs.
- 0x53 KIT REQUEST answers with the saved kit, not the working one, so it does not show any of this.
