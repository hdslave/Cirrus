# hdslave Cirrus

Cirrus is a granular texture effect for the TORAIZ SP-16. It records the last seconds of a track and plays them back as
grains, echoes, loops, stretched sound or a smeared spectrum. It has six modes, 29 presets, a touch panel and 39
parameters, and it can be played with notes.

It covers what two well-known Eurorack texture modules do, and is built on their MIT-licensed firmware
([credits](THIRD_PARTY.md)). The modules run at 24 to 48 kHz depending on their quality setting, and as low as 16 kHz.
Cirrus runs at the SP-16's full 44.1 kHz in every mode and every character.

**Cirrus in DriftOS** · Unmute the 90-second demo to hear Wave Cloud play chords and Wave Plucks take the melody.
At 0:27, a piano loop plays dry, then through each of the six modes.

https://github.com/user-attachments/assets/f1573036-d821-4bfe-ab75-d7d37a20c293

[**Download Cirrus 0.1.0 for the SP-16**](https://github.com/hdslave/Cirrus/releases/download/v0.1.0/Cirrus-0.1.0-SP-16.zip)
· [Release notes](https://github.com/hdslave/Cirrus/releases/tag/v0.1.0)
· [SHA-256](https://github.com/hdslave/Cirrus/releases/download/v0.1.0/SHA256SUMS.txt)

Version 0.1.0 has been played on an SP-16 running DriftOS. The automated tests run on a Mac and an
emulated Cortex-A9. The [instruction counts](#cost) are from emulation.

## First steps

![Grain mode on the Play tab](docs/panel/mode-grain.png)

1. Put Cirrus in a track's effect slot and play a loop.
2. Drag the sun. Across is **TIME**, how far back the grains start. Up is **SIZE**, how long they are.
3. Turn **DENSITY**. The middle is silence. Left is a regular stream of grains, right a random one. Further out is denser.
4. Tap **FREEZE** to stop recording and keep playing what is there. The clouds stop and night falls.

The selector turns the pitch by semitones, and its push toggles FREEZE.

## Modes

| Mode | What it does | TIME | SIZE | DENSITY | SHAPE |
| --- | --- | --- | --- | --- | --- |
| Grain | Grains started at a rate, by the song or by hand | place | length, reversed below a third | rate | envelope |
| Delay | Echoes, with pitch shift | multiple of the time, or the slice while frozen | — | time, or a ratio of the clock | tremolo |
| Swarm | Up to 40 overlapping grains | place | length | overlap | window, then diffusion |
| Stretch | Pitch and speed apart from each other | place | window | diffusion | low-pass to high-pass filter |
| Loop | A delay with pitch, or a loop while frozen | delay | loop length | diffusion | low-pass to high-pass filter |
| Spectral | Smears, warps, transposes and freezes the spectrum | texture | warp | smear | crush |

In Grain, SIZE all the way up crosses over into the delay.

![Spectral mode](docs/panel/mode-spectral.png)

## The panel

![While frozen, about to store](docs/panel/frozen.png)

- **The sky** is the recording. Its loudness is a bank of clouds that drifts to the right as it gets older. The middle row
  keeps to the scale below, the row behind it lags and the row in front runs ahead, so that the sky has depth. What sounds
  now is the wind above: it rises where a grain, an echo or the loop reads, as strongly as the sound is loud there, and
  blows away to the right. In Swarm it splits into many thin gusts, in Stretch it draws out into long ones. In Spectral the
  spectrum stands on the ground instead, and the built-in waves are written across the sky. The feathers high up are the
  reverb: the longer, the more. FREEZE holds the clouds and lets night fall, while the wind goes on for as long as
  something sounds. The five edges between the bands of the sky are SIZE at 0, 25, 50, 75 and 100 %.
- **The black beam** under it reads TIME in seconds, as a multiple in Delay and as a texture in Spectral. The yellow bar is
  the length of a grain. Drag on the beam to change TIME alone.
- **The window on the right** belongs to the open tab. On Play and Random it has a red point to drag, with the name of each
  direction at the edge. On the other tabs it has keys.
- **Colours:** black is what you have chosen. Yellow is the sun, which is TIME and SIZE. Red is what the red point moves,
  and what is switched on. Blue is the sound, and what is frozen. While the key says "clear", red also marks what a tap
  would delete.
- **Six columns**, one for each encoder. A dial shows its value as a slice, and for a list only the slice of the choice.
- **Tabs** (bottom row): Play, Random, Space, Seed, Input, Mod and Route. A tab changes the window on the right and what
  the six encoders do.
- **SEED** plays a grain now. Hold it for a burst. In Delay with **Hand**, two taps set the time. In Spectral it bends the
  spectrum. With **Clock** the song sets the time of Delay and Loop, so SEED does nothing there.
- **Free / Clock / Hand**: grains start at their own rate, with the song, or only when you or a note ask for one.
- **Store**, then **1–4**, keeps the recording there. Tap a number to play it again. Tap Store twice, then a number, to
  clear that memory.

## Parameters

| Tab | Encoders |
| --- | --- |
| Play | Time, Size, Pitch (−24 to +24 st), Density, Shape, Mix |
| Random | Time Rnd, Size Rnd, Pitch Rnd, Spread, Shape Rnd, Fine (±100 ct) |
| Space | Feedback, Reverb, Mix, Character, Buffer, Channels |
| Seed | Mode, Trigger, Clock (4 bars to 1/64), Density, Overlap, Freeze |
| Input | Source, Bank, Wave, Auto Gain, Gain (±30 dB), Right Out |
| Mod | Mod Shape, Mod Rate (0.02 to 20 Hz), Mod Sync, Mod>Time, Mod>Size, Mod>Pitch |
| Route | Mod>Shape, Mod>Density, Mod>Feedback, Mod>Mix, Mod>Reverb, Mod Shape |

The panel writes everything small, Mod>Time as "time, by mod" and Time Rnd as "time, random".

- **The Rnd controls** make each grain stray from the main setting. Turned right, it lands anywhere in the range. Turned
  left, it mostly stays close by. While Mod is sent to the same control, right is the amount of the modulation, and left
  is how much randomness the modulator lets in. Size Rnd and Pitch Rnd work in Grain and Delay. In the other modes they
  only set the amount of the modulation.
- **Character** is Clean, 12-bit, Tape (12-bit and darker) or Worn tape (companded, saturated, with wow and flutter). It
  colours the recording and the feedback. The dry sound stays as it is.
- **Feedback** repeats what is heard. With dense grains it can sustain itself from about 40 % up. A limiter
  holds it.
- **Buffer** on Auto is 4, 8, 10.7 or 16 seconds, by character. Fixed lengths are 1 to 16 seconds. Mono doubles them.
- **Right Out** on Trigger sends a short pulse for each grain on the right channel, to drive something else.

![The Mod tab](docs/panel/page-mod.png)

## Playing it with notes

Load Cirrus on a **PLUGIN** track and the pads and the sequencer play it. Each note starts grains at its pitch. Note 60 is
the pitch of the recording.

- With **Source** on Auto, notes play Cirrus's own waves: 12 banks of 16.
- When sound arrives on the live input, Cirrus records that and notes play it. After ten seconds without any it goes back
  to the waves. The host must support `org.sixteen.audio-input/1` for this.
- In Delay on **Hand** and in Loop on Free or Hand, a note also counts as a tap: the time between two notes sets the echo
  or the loop.
- FREEZE in Grain holds the waves that are sounding. The next notes play from the frozen recording.
- STOP lets the notes ring out. STOP a second time silences everything at once, FREEZE as well. The next note, SEED or PLAY
  brings back what is frozen. In an effect slot this takes a DriftOS newer than 0.0.7. Up to 0.0.7 Cirrus rings out there,
  and FREEZE goes on until you let it go.
- With **Trigger** on Hand, only notes and SEED start grains.

## Saved with the project

A frozen recording and the four memories are part of the project, packed without loss. In a test with drums and chords,
four seconds on the clean tape took 0.2 MB and 16 seconds on worn tape 0.5 MB. Dense music takes more, up to 2.8 MB.

## Install

Unzip the SP-16 package on your computer and drag `Cirrus.clap` and the `Cirrus` folder into the `Plugins` folder at
the root of the stick. Keep the other plug-ins in that folder. Eject the stick before removing it.
In DriftOS, choose Cirrus in a track effect slot to process a loop, or load it on a **PLUGIN** track and
select **Wave Cloud (notes)** to play the built-in waves from the pads.

## Build and test

A desktop build with its tests:

```sh
cmake -S . -B build && cmake --build build
ctest --test-dir build --output-on-failure
```

The SP-16 build, in a container with the GCC 13.3 cross compiler for `arm-linux-gnueabi` and a glibc 2.13 sysroot. The
script also checks the file and runs both test programs, and the conformance checker if you name it, on an emulated
Cortex-A9:

```sh
docker run --rm -v "$PWD":/work -w /work sp16-toolchain:v2-gcc13 sh tools/unit-check.sh
```

The release ZIP, `build-unit/Cirrus-<version>-SP-16.zip`:

```sh
docker run --rm -v "$PWD":/work -w /work sp16-toolchain:v2-gcc13 cmake --build build-unit --target sp16-zip
```

`cirrus-plugin-test <plug-in> --render FOLDER` writes a WAV of every preset, and `--shots FOLDER` pictures of the panel.
Both test programs take `--part I N`, so that parts can run side by side. The plug-in test also compares every preset with the
fingerprints in `tests/sounds.inc`, because the sound of Cirrus is settled ([why](docs/design.md#the-sound-is-settled)).

## Cost

`tools/cost.sh plugin` counts instructions on an emulated Cortex-A9. Here are the highest counts in three
continuous runs of 1,000 blocks at 64 frames per block with GCC 13.3. The two-block column gives the largest
sum for two consecutive blocks.

| Run | One block | Two blocks |
|---|---:|---:|
| Asleep | 1,768 | 3,536 |
| Melted (heaviest factory preset) | 84,948 | 166,788 |
| Swarm with random setting changes | 99,067 | 197,892 |

For runs with gaps in the measurement, such as stopping and waking, `pair` counts the two measured calls
on either side of a gap too. Time on an SP-16 still needs to be measured.

[docs/design.md](docs/design.md) explains how it works and where it differs from the modules on purpose.

## Donate

If Cirrus is useful to you, you can support its development at <https://ko-fi.com/hdslave>.

## Licence

MIT, see [LICENSE.txt](LICENSE.txt). [THIRD_PARTY.md](THIRD_PARTY.md) names the work by others that Cirrus is built on, and
its licences. "TORAIZ" and "SP-16" are names of their owners' products. Cirrus is an independent project.
