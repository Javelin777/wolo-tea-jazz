# WOLO TEA JAZZ

**A jazz-chord tea house for the VIBE Box / VIBE FM.** Sixteen hand-voiced
jazz chords — ii–V–I–vi in C, D, E♭ and F (Dm9, G13, Cmaj9, Am9, …) — sit
on the touch screen as tiles and on the 16 RGB pads. Tap a chord and the
house band wakes up behind the red curtains: walking bass with chromatic
approaches, ride hats, and Rhodes-style comping, all swinging. Steam rises
over the tea cup while the current chord glows in big letters.

Built for **The Firmware Hub VIBE Box Challenge** (Build a Vibe). Open
source under GPL-3.0.

## How to play

| Control | What it does |
|---|---|
| Touch tiles / 16 pads | Play a chord (velocity = how hard the tea is poured). Pad colours: ii teal, V amber, I rose, vi violet |
| **PLAY** (or F6) | House band on/off: walking bass + ride hats + comping |
| **F1–F4** | Auto ii–V–I–vi progression in C / D / E♭ / F (a new chord every two bars) |
| **F5 / K1** | Auto chord changes on/off |
| **Encoder 1** | Filter (how mellow the room sounds) |
| **Encoder 2** | Tempo, 60–160 BPM |
| **Encoder 3** | Dotted-eighth delay mix |
| **Encoder 4** | Comping density — how busy the pianist is |
| **Encoder A / B** | Transpose (±6 semitones) / volume |
| **DATA wheel** | Swing amount |
| **K2 / K3 / K4** | Bass on/off · drums on/off · MIDI out on/off |
| **Keys / MIDI in** | Play a melody over the changes |
| **HOME** | What every control does |

Everything works **without pads and without keys** — the VIBE Box way:
touch tiles, F-keys, K-keys and encoders cover the whole instrument.

## VIBE features used (things the FM-1 does not have)

- **480×320 colour display** — an animated tea-house scene drawn every
  frame: red stage curtains with gold trim, swaying lanterns, steam over
  the cup, the current chord in big type, touchable chord tiles and the
  four encoder values.
- **Touch screen** — the 16 chord tiles are tapped directly on the display.
- **16 velocity-sensitive RGB pads** — one chord per pad, lit by harmonic
  function; the sounding chord glows.
- **Stage second screen** (960×540) — the tea house wide: chord tones
  floating on a staff, level lanterns, big tiles. The instrument is fully
  playable without it.
- **MIDI out** — chord voicings on channel 1, walking bass on channel 2,
  so the tea house can drive your other synths.
- **MIDI in / keys** — a soft lead voice for melodies over the changes.

## Build

You need the [VIBE FM SDK](https://github.com/Vibe-FM-SDK/vibe-fm-sdk) and
Zig 0.13.0 on your PATH (or `ZIG=/path/to/zig`):

```sh
git clone https://github.com/Vibe-FM-SDK/vibe-fm-sdk.git
cd vibe-fm-sdk
sh tools/build.sh /path/to/wolo-tea-jazz
```

That produces `build/wolo-tea-jazz.wasm` and `build/wolo-tea-jazz.zip`.
Drop the `.zip` onto VIBE FM VST, or the `.wasm` onto the
[Playground](https://play.thefirmwarehub.com/), and order tea.

## Files

- `wolo-tea-jazz.c` — the whole instrument, one original C file
  (chords, house-band scheduler, voices, delay, both screens).
- `firmware.json` — the firmware card (name, licence, touch mode, stage).
- `fmhub.json` — Firmware Hub listing data.
- `icon.png` — 960×540 tile art.
- `LICENSE` — GPL-3.0.

## Licence

GPL-3.0-only. Copyright (C) 2026 WOLO LAB. The VIBE FM SDK headers it
builds against are Apache-2.0 (Sven Trogus / The Firmware Hub).

## v1.3 - living tea house

Thermal-colour living visuals: chord tones swim as koi, the bass pulses under
the tea table, drums are fireflies, lanterns breathe, tea steam swirls - all
driven by the actual playing. Humanised performance: bass pushes, brushes lay
back, comping anticipates, phrases breathe.

## Sample credits

- Rhodes: jRhodes3d (1977 Rhodes Mark I Stage 73), sampled by Jeffrey Learman,
  CC BY 4.0 - https://github.com/sfzinstruments/jlearman.jRhodes3d
- Double bass pizz: VSCO-2-CE, Versilian Studios, CC0 1.0
- Brush drums: Karoryfer Swirly Drums, CC0 1.0

See SAMPLE-CREDITS.md for details.
