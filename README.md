# Orcaputer

[Orca](https://github.com/hundredrabbits/Orca) with a built-in synth, on the **M5Stack Cardputer ADV**.
Write Orca on the Cardputer's keyboard and it plays through the Cardputer's own speaker or headphone out, with 16 sounds (one per MIDI channel), two tempo-synced LFOs per sound, a shared reverb and delay, and a key lock. It also shows up on a computer as a USB MIDI device called **ORCAPUTER**, so the same grid can play your DAW.

## Please read first: this is shared as-is

This is a hobby project given away for anyone to use, learn from and change. It comes **as-is, with no support, no updates and no promise that it will work on your device.** If something doesn't work, working it out is up to you; the code is open so you can. You are warmly encouraged to fix it, improve it and share your own version. There is nobody behind this to ask, so please don't expect replies to questions or requests.

**Independent project. Not affiliated with, or endorsed by, Hundred Rabbits or M5Stack.** Orca is by Hundred Rabbits (MIT licence, included in `Licenses/`). The Orca engine here is a C++ port that was checked against Orca's own interpreter.

## Install

Download the files from the **Releases** page.

- **With Launcher (on the Cardputer, no computer):** copy `orcaputer-app.bin` to the SD card and install it from Launcher.
- **With esptool (any computer):** hold the Cardputer's G0 button while plugging it in, then
  `esptool.py --chip esp32s3 write_flash 0x0 orcaputer-full.bin`
  (`orcaputer-full.bin` is the whole image, to be written at 0x0.) M5Burner and web flashers can use the same file.
- **From source:** install [PlatformIO](https://platformio.org), then `pio run -t upload` in this folder.

An SD card is optional. With one, patches live in `/orca/` on the card (plain `.orca` text files, the same as desktop Orca). Copy the `patches/` folder's files there to try the examples.

After installing, the Cardputer starts as a USB MIDI device. To flash it again later, hold G0 while plugging it in.

## Keys

The Cardputer's arrows are **fn + ; . , /**.

| Keys | What it does |
|---|---|
| fn + arrows | move the cursor (fn+shift: grow the selection, fn+alt: drag it, fn+ctrl: jump by the grid) |
| letters, numbers, symbols | write into the grid |
| ENTER | insert mode on/off (in insert mode the cursor steps right as you type) |
| SPACE | play / stop |
| `<` `>` | tempo down / up by 1 |
| `[` `]` | volume down / up (0 to 10) |
| TAB | the synth pages (TAB again: back to the grid) |
| ctrl+S / ctrl+O / ctrl+N | save / open / new grid |
| ctrl+Z / ctrl+Y | undo / redo |
| ctrl+C / ctrl+X / ctrl+V / ctrl+A | copy / cut / paste / select all |
| ctrl+F | step one frame |
| ctrl+R | stop and rewind to frame 0 |
| ctrl+? | comment the selection |
| ctrl+U / ctrl+L | selection to upper / lower case |
| ctrl+ + / ctrl+ _ | text bigger / smaller |
| ctrl+K | the command line (below) |

### Commands (ctrl+K, type, ENTER)

`play`, `stop`, `bpm 90`, `save name`, `open name`, `new 40x14`, `size 40x14`, `find text`, `write text`, `frame 0`, `lock`, `lock off`, `lock A minor`.

**Tempo in a patch:** if a patch has `bpm` followed by a number anywhere in it, for example in a comment `#my patch bpm72#`, opening it sets that tempo.

## The synth

Each MIDI channel (0 to F) has its own sound. Orca's `:` operator plays them: `:a3C` plays channel **a**, octave 3, note C.

**TAB** opens the easy page:

| Row | |
|---|---|
| CHANNEL | which channel you are editing (0-F also picks it) |
| ENGINE | MACRO, FM4, HYPER (chords) or DRUM |
| SOUND | every sound of that engine: 16 made for the card plus 70 presets |
| TONE, SHAPE, SPACE, LENGTH | four knobs over the chosen sound; 50 is the sound as made |

fn + up/down picks a row, fn + left/right changes it (hold shift for bigger steps). ENTER plays a test note. **M** opens the full page with every setting, and M again comes back. **ctrl+S on the synth page** saves all 16 sounds and the effects to `/orca/synth.bin`.

The full page's rows are numbered 0 to z, and Orca's **`!` operator sets them from the grid**: `!a9z` sets channel a, row 9 (cutoff) to the top. Some rows:

| Row | Setting |
|---|---|
| 9 / a | cutoff / resonance |
| c d e f | attack, decay, sustain, release |
| j / k | reverb send / delay send |
| l m n | room size, delay time, feedback (shared by all channels) |
| p q r s | LFO 1: where to (cutoff, pitch, the engine's two main settings, level, pan, resonance), depth, rate (32 bars to 1/32 at the tempo, then free speeds), wave |
| t u v w | LFO 2, the same |
| x | delay synced to the tempo (1/32 to 1/2) |
| y / z | key lock: key / scale |

The LFOs keep running from note to note and restart with the bar when you press play.

## Key lock

Off by default. When on, every note on a non-drum channel moves to the nearest note of the chosen key and scale before it plays (and before it leaves over USB MIDI). Use it for patches whose notes could be anything; leave it off for patches that already write their notes out.

`lock A minor`, `lock f# dorian`, `lock eb major`, `lock d min penta`; `lock` alone switches it on/off; `lock off`. Scales: major, minor, dorian, phrygian, lydian, mixolydian, major pentatonic, minor pentatonic, harmonic minor, whole tone. The bottom line of the grid shows it next to the tempo, e.g. `72 AMIN`.

## Patches

`patches/` has four examples. They set their own tempo and use the 16 starting sounds.

| Patch | Tempo | Key | |
|---|---|---|---|
| room_arp | 72 | A minor | muted keys arp, a rare plucked answer, a long root note every 2 bars, the keys' cutoff drifting |
| glass_slow | 58 | D dorian | sparse FM bells, a pad every 2 bars, rare high ticks, the bells' reverb drifting |
| tide_pulse | 96 | F# minor | plucks, a soft sub, quiet hats, a rare metal ring, the plucks' delay drifting |
| felt_one | 64 | C major | one 12-note figure under a 5-of-16 gate, so it shifts slowly against itself |

## Differences from desktop Orca

- `;` (UDP), `=` (OSC) and `$` send nothing (the cells are still locked the same way).
- The largest grid is 80 x 20, and big grids need free memory.
- The synth runs at 24 kHz with up to 10 voices; when it is busy the oldest notes fade out to make room.
