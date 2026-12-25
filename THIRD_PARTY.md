# Work by others

Cirrus's own code is under the MIT licence in `LICENSE.txt`. The plug-in file also contains, or is derived from:

| Part | Where | Licence |
|---|---|---|
| Firmware of two Eurorack texture modules, Clouds and Beads, and its library stmlib, by Emilie Gillet | `src/dsp/` | MIT, `licenses/eurorack-MIT.txt` |
| CLAP headers, by Alexandre Bique | `external/clap/` | MIT, `licenses/clap-MIT.txt` |
| sp16plugins headers, plug-in plumbing, canvas and build files | `external/sp16plugins/`, `src/plugin_base.*`, `src/canvas.*`, `cmake/`, `package.sh` | MIT, `licenses/sp16plugins-MIT.txt` |
| GNU C++ library and libgcc, linked in | the unit build | GPL-3.0 with the GCC Runtime Library Exception |

## The texture modules' firmware

Source: <https://github.com/pichenettes/eurorack>, commit `f4cfa76`, with stmlib at commit `e3bd7c9`. Its README puts the
code of the STM32F projects, which these two are, under the MIT licence.

Cirrus is not made, endorsed or supported by the author of that firmware or by the company that sold the modules. Their
names are used here only to say where the code comes from. They appear nowhere in the plug-in, its presets or its panel.

**Unchanged:** the waves of the synthesis part, 12 banks of 16 (`src/dsp/waves_data.cpp`).

**Followed closely:** the laws that turn a control into a length, a rate, an envelope or a gain.

**Changed:** everything else was rewritten or adapted for this plug-in.

- Every mode runs at the host's sample rate. Times, frequencies and filter coefficients that the source gives in samples
  are worked out from seconds and hertz.
- The recording is stereo at up to 16 seconds, with its own reader for the Cortex-A9's NEON unit.
- Seeds, clocks, notes, the modulator, memories, saved recordings and rest belong to this plug-in.
- `docs/design.md` lists the differences that can be heard.
