# Cirrus: design

A texture effect for the TORAIZ SP-16 that covers what two Eurorack texture modules by Emilie Gillet do,
built on their MIT-licensed code and run at the SP-16's own sample rate. `THIRD_PARTY.md` names the source and says what
was changed.

## Sample rate

The first module runs at 32 kHz (16 kHz in its low quality settings). The second runs at 48, 32 or 24 kHz, by quality.
Here every mode and every character runs at the host's rate, 44.1 kHz on the unit. A character keeps the sound of its
quality setting (quantisation, saturation, darker feedback, wow and flutter) and its buffer length, not its low rate.
Times, frequencies and filter coefficients written in samples in the source are converted to seconds or hertz.

## Blocks

The wet path runs in fixed 32-frame blocks counted from the reset, whatever block sizes the host uses, so output does
not depend on how the host cuts its blocks. The wet sound is one block (0.7 ms) late. Reads from the buffer are moved
31 frames towards the record head to make up for it, so echoes land where they should. The dry sound passes straight
through, bit for bit at MIX 0 and REVERB 0.

## The sound is settled

The owner chose this sound by ear, on 2026-12-25, over a version that measured better: less noise, no thump at FREEZE, no
clicks when settings change, steadier levels. So measurements do not decide here. Work on speed may not change a single bit
of the output, and a change to the sound waits for the owner's word. `tests/sounds.inc` holds a fingerprint of every preset,
taken from the build that was chosen, and `tests/plugin_test.cpp` compares with it.

What belongs to this sound, so that nobody mends it by accident:

- The tape holds plain 16-bit samples, rounded without dither, and is read with a cubic Hermite curve through four of them.
  A grain that plays faster lets treble fold back, and very quiet sound breaks up on the coarser tapes.
- Dense grains of the same place add up and lean into the limiter.
- FREEZE, and other changes of a setting while sound plays, may click or thump.
- In GRAIN, long grains can fall silent a moment after FREEZE.
- SPECTRAL is out of tune at some settings of PITCH.

The one thing that was changed since, on the owner's word of the same day, is how everything ends: see "STOP" below. Nothing
that plays is touched by it.

## STOP

- The first STOP releases the notes, and echoes and reverb ring out. The second one is a choke (`NOTE_CHOKE` or CC 120), and
  silences everything at once: notes, tape, echoes, reverb and the triggers on the right output. What was heard last fades
  within three milliseconds.
- With the song stopped, nothing sounds after that until a note, SEED or the start of the song, or a live input that is
  recorded. What FREEZE holds comes back with them. FREEZE let go before that drops the recording, so it does not come back
  by surprise. The hiss of an open input (below -50 dB) does not bring back the triggers on the right output.
- While the song plays, a choke (a choke group, or BYPASS) ends the notes, and what FREEZE holds sounds on. No note would
  come to bring it back.
- STOP, FREEZE, a note and PLAY may all come at the same frame. A choke therefore only fades what was heard and leaves a mark.
  The rest is decided in one place, once per block, when FREEZE is known as well (`Engine::hush`).
- A silenced Cirrus rests as soon as its meters have fallen, also with FREEZE on: the engine is not called, and its page is
  not drawn again. While PLAY would bring something back it does not tell the host that it sleeps, since a song that starts
  wakes no plug-in.
- A reset or a start at another rate wakes nothing that STOP silenced. A reset also empties the diffuser. The first version
  did not, so STRETCH and LOOP let up to half a second of old sound burst out of an effect that was switched off and on.
- The output is written straight into a ring of five blocks, and the fade is that ring read backwards. So STOP costs nothing
  while Cirrus plays.
- An effect has to be told as well. A host that sends its effects no choke leaves them to ring out, or FREEZE to go on.
  DriftOS does so up to 0.0.7. Newer ones (main from `69a081035`) fade the slot out, reset the plug-in and then choke it.

## Modes

| Mode | Follows | What the main controls do |
|---|---|---|
| GRAIN | second module, granular | TIME where grains start, SIZE length (reverse below 1/3), DENSITY regular < 0.5 < random, SHAPE envelope |
| DELAY | second module, SIZE at maximum | DENSITY base time or clock ratio, TIME multiple 1–16, or the slice while frozen, SHAPE tremolo, SIZE RND tone |
| SWARM | first module, granular | overlap-driven clouds of up to 40 grains, SHAPE window then diffusion |
| STRETCH | first module, pitch shifter / time stretcher | WSOLA with a one-bit correlator, SHAPE filter, DENSITY diffusion |
| LOOP | first module, looping delay | delay, or a loop while frozen, SHAPE filter, DENSITY diffusion |
| SPECTRAL | first module, spectral madness | 4096-point phase vocoder with 7 textures |

SIZE above 0.99 in GRAIN crosses over to the delay engine and comes back at 0.98, as on the module.

## Functions with no jack or button on the SP-16

| On the modules | Here |
|---|---|
| SEED latched / external clock / button and gate | TRIGGER: FREE / CLOCK (host tempo) / HAND (screen, or notes) |
| V/OCT | notes, on a PLUGIN track. Key 60 is the recorded pitch. The waves play the key itself |
| CV inputs and attenuverters | a modulator (LFOs, sample and hold, smooth random, envelope follower) that can be routed to TIME, SIZE, SHAPE and PITCH through the same attenuverters, and by amount to DENSITY, FEEDBACK, REVERB and MIX |
| Assignable CV | the four amounts above |
| Audio input detection | SOURCE AUTO, on an instrument track: the waves until something is heard on the live input |
| Four saved buffers | four memories, saved with the project |
| Buffer backup at power off | the frozen buffer is saved with the project |
| Grain trigger output on R | RIGHT OUT: TRIGGER |
| Quality button | CHARACTER, with BUFFER for the length alone and CHANNELS for mono |

SIZE RND and PITCH RND scatter the grains of GRAIN, and in DELAY they filter and detune the echoes. The first module has
neither control. In its modes they only set how far the modulator moves SIZE and PITCH.

## Buffer

AUTO takes the length of the module's quality setting: 4 s for CLEAN, 8 s for 12-BIT, 10.7 s for TAPE, 16 s for WORN TAPE.
Fixed lengths run from 1 to 16 s in stereo. MONO doubles them in the same memory. The memory is taken once, when the
plug-in starts: 6.3 MB for each instance, of which the tape is 2.8 MB and the one that waits for a recording to be loaded
is as large again. A full 16 s memory slot adds up to 2.8 MB. A saved project holds the frozen recording and the memories,
packed without loss. The drum loop and chords of the test come to 20 to 40 % of their size. Dense music takes more.

## Notes and waves

The host says whether the plug-in is an effect on a track or an instrument. An instrument may have a live input, and the
host does not say whether anything is plugged in there. So SOURCE at AUTO listens:

- On an instrument track it plays the waves. As soon as the live input is louder than about -50 dB it records that
  instead, and it goes back to the waves after ten seconds without any.
- As an effect it always records the track. A silent track stays silent.

On an instrument track the waves sound only while a note is held, also in FREE and CLOCK. Otherwise a track with nothing
playing would drone. As an effect with SOURCE at WAVES there are no notes, so the waves keep sounding.

In GRAIN each grain is a piece of a wave. In the other modes the wave of the last note is what gets recorded. A recording
of the waves remembers its key, also in a saved project, and notes transpose it from there once it is frozen.

FREEZE in GRAIN with the waves holds the grains that sound, as on the module, and starts none by itself. Notes and SEED
pressed after that play from what was recorded of the waves. They take the places of the held grains one by one.

Notes and SEED also act with the clock, between its ticks. DELAY and LOOP are the exception: there the ticks set the
time. In SPECTRAL a tick or SEED bends the spectrum, and notes only transpose it.

## Even cost

A dropout comes from one block that takes too long, so no block may do much more than its neighbours:

- A spectral frame is cut into about a hundred parts for each side, which the 32 blocks of a hop share evenly.
- The picture of the recording is only made while the page is open, over 16 blocks.
- No reset clears a large memory at once. The reverb and the diffusion wipe what is stale just before they first read it, and
  SPECTRAL wipes its textures over 32 blocks.
- At most 40 grains sound at once, and grain starts are bounded by that.
- Loading a project or a memory unpacks on the main thread. The audio thread takes over a finished recording.

## The host

DriftOS saves the whole state of a plug-in, and looks through the plug-ins of all 16 tracks, whenever a plug-in says that
its state has changed. So it says so once for each control, when a drag on the panel ends, and never while it only plays.
Recordings are packed without loss, once for each FREEZE and not for each save, and one that was loaded is not packed
again. With the page closed there are no redraws, and in silence no calls at all. `tests/plugin_test.cpp` counts the calls.

## Rest

When nothing sounds and nothing can, the engine stands still and the plug-in tells the host to let it sleep. Echoes are
forgotten while MIX is all the way down. Turning a knob on a silent track does not wake it. It starts afresh at the exact
frame of the first sound or event, so a host that keeps calling it and one that does not get the same output.

## Panel

One page of 780 × 285. The recording fills the window at the top left: TIME across, SIZE upwards. The window beside it
belongs to the current tab. Both stand on one black beam, which carries the scale of TIME and the names of what is above it.
Below are the modes, the keys with the four memories, six dials in the order of the encoders, and the seven tabs. A tab also
selects the encoder page of the same name. The hardware selector changes PITCH by semitones, and its push toggles FREEZE.

The look is a plain instrument with a window to the sky:

- **One grid.** Six columns of 130, one for each encoder. In every row, signs, round keys and dials share the middle at 30,
  and words the left edge at 57. Words stand on common lines, start at the left and are never centred. An upright name runs
  along the direction that it names.
- **One structure.** The beam and the post between the windows are black, and so is what is chosen: the mode hangs from the
  beam, the tab stands on the lower edge. There are no frames, shadows or soft corners.
- **Two kinds of key.** Round ones are played (FREEZE, SEED). Square ones set something.
- **One alphabet**, drawn for this panel from rings, bars and dots by `tools/panel_letters.cpp`. It is small letters only, but
  for the capitals in dB and Hz. An empty memory is an outline with nothing in it.
- **Three colours, one task each.** Yellow: the sun, so TIME and SIZE, with their dials. Red: what the point in the right
  window and the switches move, and what CLEAR would delete. Blue: the sound, its pictures, and what is frozen. Dials
  without one of these tasks are black.
- **The sky is a poster.** Six flat bands, whose edges are SIZE at 0, 25, 50, 75 and 100 %. Loudness is the clouds,
  which drift with the age of the sound. TIME and SIZE are the sun and its needle. What sounds is the wind. Reverb is the
  feathers high up. FREEZE holds the clouds and turns day into night, and the sun into a moon; the wind goes on.
- **Depth without shadows.** Three rows of clouds, paler and lower towards the front. Only the middle one, in two folds,
  keeps to the scale of TIME. The one behind goes at 0.42 of its speed and the one in front at 1.38, as things further off
  and nearer do. Their edges are lit from the side where the sun stands. Some of the wind blows behind the clouds.
- **Signs show what happens to a sound.** Grain: a round tone cut into slices. Delay: a bar and its weaker echoes. Swarm:
  many dots, no two alike. Stretch: pulled apart. Loop: round again. Spectral: a prism. Clean: a smooth wave. 12-bit: the
  same wave in steps. Tape: a cassette. Worn: a cassette that is warped, as its pitch is. Freeze: ice. Seed: one grain.
- Every colour is exact in 16 bits (5, 6 and 5), so the page looks the same on either kind of screen.

The cloud banks are drawn from their upper edge: every dome lowers the edge of its columns (`Skyline`), then `Canvas::banks`
paints strips of eight columns, and each layer only down to where a layer in front of it is whole. Drawing the discs one over
the other paints the same pixels again and again. `Canvas::ribbon` goes by strips as well. `testShapes` compares both with a
painter that takes one pixel after the other.

`Weather` moves the sky. The engine tells the place of its tape in steps of 512 frames, 11.6 ms, which is uneven against
pictures 33 ms apart. So the clouds run on by the host's clock at the speed of the tape and are drawn gently towards the
place that the engine tells. The sun, the loudness and the spectrum glide to their values in the same way. The wind is kept
as strength along seven lines, 66 places each: whatever reads the tape adds to it there, and it moves to the right and
fades. Nothing appears or disappears from one picture to the next.

## Deliberate differences

- The dry sound is never coloured, limited or delayed. The modules quantise it and run it through their limiters.
- Input gain and automatic gain act on what is recorded, not on the dry sound.
- One reverb serves every mode (the second module's delay lengths). It is fed with everything that is heard, and keeps
  each module's own laws for amount, time and tone.
- Wow and flutter and the limiter act on the wet sound only.
- The spectral window keeps 4,096 points: 93 ms here, 128 ms at 32 kHz.
- After ten seconds without input the second module starts to play its waves. Here only an instrument track does that.
- With the waves frozen the second module starts no new grains at all. Here notes and SEED still do.
- The second module ignores a clock slower than one tick in four seconds. Here ticks further apart than the buffer is
  long are halved until they fit.
- An external clock faster than the grain rate is not followed at audio rate.
- PITCH moves in semitones, with FINE for cents.
