# AUDILUNE v1.0

[![License: GPL-3.0-only](https://shields.io)](LICENSE)

**AUDILUNE** is custom open-source synthesizer, sampler, and groovebox firmware for the **M-VAVE FM-1** (`AC7911B`), created and designed by **David MacArthur**.

Forked from upstream [hugelton/Felucca](https://github.com), AUDILUNE re-architects the FM-1 into an approachable, immediately playable **5-Track** standalone studio instrument featuring a pure black, white, and turquoise interface with customizable color themes, always-live USB-C audio sampling, chromatic/chop track playback, classic synthesizer emulations, and expanded per-track effects.

## Overview & Architecture

- **5-Everything Symmetry:** 5 unrestricted tracks (`TRK 1..5`), independent per-track patterns (`PATTERN 1..5`, targeting up to 128 steps per pattern), and 5 uniform save slots (`1..5`) for patterns, tracks, and projects.
- **Tactile Zero-Hijack Controls:** Dedicated musical keyboard with smart 8-voice polyphony (bass/kick protection) and progressive hold aftertouch, paired with consistent, fixed-function controls, circular list wrapping, single-tap faceplate page navigation (`HOME`, `SEQ`, `ARP`, `FX`, `ENV`, `LFO`, `EDIT`, `SAVE`, `GLO`), and a built-in session timer (`OFF`, `15M`, `30M`, `45M`, `60M`) with `TIMES UP` title-bar alerts.
- **Live Performance & Motion Tools:** `Time Travel` live rewind and fast-forward scrubbing with 220 ms snap-back, spring-loaded `GRAVITY` effects (including `BLACK HOLE` panning swirl and degradation) with 220 ms snap-back, and `ARPHORD` harmonic chord arpeggiation.
- **Integrated Track Sampling:** Always-live USB-C Audio-In with single-tap `REC` directly onto any track, plus built-in `ONE-SHOT`, `CHOP` (16 white keys), and `CHROMATIC` playback modes.
- **Sound Engines & Effects:** Classic analog/digital synth emulations, formant vocal synthesis, NZ birds & nature soundscapes, 10 built-in drum kits, and 16 per-track FX slots (including `GRAVITY` and `SWING`) plus 3 open user FX slots (`.ALFX`).

## Hardware Compatibility & Flashing

- **Supported Hardware:** M-VAVE FM-1 (`AC7911B`) only.
- **Newer FM-1 Flash Chips:** Units equipped with `UC25HQ80` flash (JEDEC ID `0xB36014`) are supported. Always back up your projects and presets before flashing firmware, and keep a copy of the official V15/V16 firmware for recovery via M-Flasher or the upstream Felucca Web Installer.

## Project Resources

- [AUDILUNE Repository](https://github.com/AUDILUNE/AUDILUNE)
- [Upstream Felucca Repository](https://github.com)
- [Building from Source](BUILDING.md)

The firmware builds upon Felucca-Engines (MIT) for core DSP sound engines and felucca-bsp (MPL-2.0) for the FM-1 hardware abstraction layer.

## Credits and Licence

AUDILUNE is free software licensed under [GPL-3.0-only](LICENSE). The underlying sound engines, hardware layer, and Hügelton Sample Pack (CC0 1.0) retain their respective licences. See [CREDITS.md](CREDITS.md) and [LICENSING.md](LICENSING.md) for full details.

M-VAVE and FM-1 are trademarks of their respective owners. AUDILUNE is an independent open-source project and is not affiliated with, endorsed by, or supported by M-VAVE.

- Copyright (C) 2026 David MacArthur (AUDILUNE)
- Forked from Felucca — Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments
