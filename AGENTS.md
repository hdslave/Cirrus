# Notes for coding agents

**hdslave Cirrus** is a CLAP effect for the TORAIZ SP-16, to the sp16plugins standard (SPEC 0.2). Its CLAP
id is in `src/plugins.h`. The SP-16 build is `Cirrus.clap`: 32-bit ARM, soft-float calling convention, glibc 2.13 or older.

## Rules

- **Fixed for saved projects.** Parameter ids, choice orders, ranges and preset keys never change once released. Add new
  ones at the end.
- **The sound is settled.** The owner chose it by ear. A change for speed or tidiness may not move one bit of the output, and
  a change to the sound, also one that measures better, waits for the owner's word. `tests/sounds.inc` holds the fingerprints.
  Never renew them to make a test pass. `docs/design.md` lists the rough edges that belong to it.
- **Same output for every block size.** The wet path runs in fixed blocks of 32 frames, and rest begins and ends on an exact
  frame. `tests/plugin_test.cpp` renders every preset in split blocks and compares.
- **The audio thread** never allocates, locks or opens files. `Engine::capture` and `recall` run on the main thread and
  hand recordings over through atomics.
- **No globals with state.** A host may run several instances on different threads.
- **Cost.** A block of 64 frames has 1,451 µs for the whole host. Count instructions with `tools/cost.sh` before and after a
  change to `src/dsp/`. Avoid integer divides, 64-bit conversions and libm calls in loops, and look at the listing: GCC
  splits some NEON comparisons into single lanes.
- **Panel.** Strokes of 2 px or more and gaps of about 4 px: hosts shrink the page to 69 %. A partial repaint must give the
  same picture as a full one, which the test checks with each parameter on each tab in each mode. What moves by itself (the
  sky, the lamp, SEED, the modulator's and the input's key) is a small rectangle of its own, so that nothing else is
  painted thirty times a second. `docs/design.md` has the look and what each colour means.
- **The sky's motion** (`src/weather.cpp`) goes by the host's clock (`now_ms`), never by the number of pictures. The same
  moment twice must give the same picture, and without a clock everything stands where it would settle. The page asks for
  another picture only while something moves.
- **Names.** No trademarks in the plug-in's name, presets, panel or art. The source of the engine is credited in
  `THIRD_PARTY.md` and `licenses/` only.
- **Nothing from the SP-16's own firmware** goes into this repository.
- **Commits** use Conventional Commits and the no-reply address. Pushing, releases and names wait for the owner's word.

## Check

```sh
cmake -S . -B build && cmake --build build && ctest --test-dir build --output-on-failure
```

Then `tools/unit-check.sh` in the SP-16 toolchain container. See the README.
