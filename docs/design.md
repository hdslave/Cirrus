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

## Tape

The recording is kept as 16-bit numbers, which is what the memory allows. Three things keep that from being heard:

- **Splines.** What is stored are the coefficients of a cubic B-spline through the samples, so a grain at another pitch
  reads four neighbours and gets a curve that is nearly flat up to 15 kHz. A sound at the recorded pitch comes back as it
  was. The coefficients of loud treble are larger than the samples, so everything is stored at half level.
- **Dither.** Rounding is random and its error is fed back, so quiet sounds fade into a faint hiss at the top of the
  spectrum instead of breaking up. A tone at -60 dB comes back with 40 dB less distortion than without. The price is about
  6 dB more hiss on the clean tape, nearly all of it above 6 kHz.
- **Slower copies.** The tape is also written at a half, a quarter and an eighth of the rate, filtered. Grains that play
  faster read the copy that fits, so treble that no longer has a place is gone instead of folding back. The copies are
  written in every block. That costs a little always, and no block has to catch up.

12-BIT and TAPE round to 12 bits and WORN TAPE compands to 8 bits after the same steps.

## Levels

The wet sound meets a limiter that holds it at 0.9. It begins softly at 0.8, because a hard corner would tick when a
sound first gets that loud. After a short peak the level is back within half a second, so a drum hit does not hold down
what follows. A second, slower follower keeps the level of a sound that stays loud even between its waves: a 60 Hz tone at
twice the limit has 92 dB less distortion than tone. What is faster than the limiter, and what builds up in the reverb,
bends towards 2 instead of going on without end. Nothing up to 0.8 is touched.

Grains that overlap add up. Those that play different things add up like noise, and the modules' own rule, one over the root
of their number, keeps that level. Those that read the same place at the same moment are in step and add up in full: up to
14 dB more with long, dense grains, which the limiter would then press flat. So GRAIN and SWARM look in every block where
their grains read. They add up the levels of those that are within 1.5 ms of each other, and the root of the sums' squares
tells how loud all grains are together. Grains of the built-in waves are in step at the same pitch and phase, so there the
sum is one of arrows. What is well above a single grain is turned down, within a few milliseconds, and a grain by itself is
left as it is: a cloud that starts does not burst, and one that falls out of step at FREEZE or a turn of PITCH leaves no
hole. This holds as well while TIME is modulated or a little random, while the recording is still short, and with FREEZE.
Dense sound stays within about 6 dB of the input. Dense grains sustain themselves from a FEEDBACK of about .6 in GRAIN and .8
in SWARM. Without this it was .4.

The built-in waves are recorded at the level at which the hardest note stays just below the limiter, so notes keep their
full range from soft to hard, about 7 dB, in every mode.

## Spectral

A partial that is moved is played at its own phase, which turns with the frequency it was moved to. Every partial beside a
louder one takes the louder one's phase and half a turn, as the window makes it in the recording. Without the first, a
transposed or frozen chord smears over the keys between. Without the second, neighbours cancel each other, and how much
depends on the moment at which PITCH was turned: up to 15 dB. The module does neither. Above 11 kHz, partials move without
this care.

SHAPE below the middle rounds the levels of the partials down to coarse steps, so the faint ones go. The module's steps are
fixed, made for a signal as hot as a module's, and at the level of a track they leave nothing. Here they are a share of the
loudest partial of the last second or so.

DENSITY below the middle renews only some of the partials, by chance, in every frame. At 0 a partial waits a minute on
average, so a new sound comes in slowly.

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
plug-in starts: 11.3 MB for each instance, of which the tape and its slower copies are 5.3 MB and the tape that waits for
a recording to be loaded is as large again. A full 16 s memory slot adds up to 2.8 MB. A saved
project holds the frozen recording and the memories. They are packed: music on the clean tape takes about 60 % of its
size, 12-BIT and TAPE 40 %, WORN TAPE 30 %.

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

## No clicks

Whatever is switched while sound plays fades or slides within 1 to 25 ms: mode, character, buffer, channels, source,
FREEZE, the memories, and notes in DELAY and LOOP. Echoes and loops move to a new place by a crossfade when the way is
long, and by a glide when it is short. A loop is shorter than the recording by the length of its seam's fade. The SHAPE
filters and all levels move a little in every block. SEED in SPECTRAL and SIZE fully up there still cut hard. That is what
those two do.

What a choke, or FREEZE in DELAY, breaks off cannot fade by itself: its echoes are gone. So the last 3 ms are played
backwards while they fade. That keeps the pitch. A level that is held and let go instead would thump under a hi-hat. Playing
backwards puts a corner into a low sound, so there the way the wave was going is added for a moment.

Short edges of grains, echoes and slices are round, not straight, at the same speed. A grain that has to go because the
next hits come fast ends softly, within half a millisecond or more, in one of 8 spare places if its own is taken.

A choke silences everything at once, reverb included, within 3 ms. After it a live input is heard again. It forgets the
recording unless FREEZE is on, and the up to 31 frames of input that wait for their block, which high feedback would build
up again. On an instrument track, a frozen recording then stays silent until the next note.

After a reset the engine sounds bit for bit like a new one. No reset clears a large memory: what is older than the reset is
known not to count, and the reverb and the diffusion wipe what is stale just before they read it for the first time.

`cirrus-quality clicks` switches every control 6 seconds long in every mode, at three pitches and frozen, and measures what
that adds above 6 kHz to a bass tone. `cirrus-quality thumps` measures what the same changes add below 600 Hz to high tones.

## Even cost

A dropout comes from one block that takes too long, so no block may do much more than its neighbours:

- A spectral frame is cut into more than a hundred parts for each side, which the 32 blocks of a hop share.
- The picture of the recording is only made while the page is open, over 16 blocks.
- The memory of the reverb and the diffusion is wiped as it is read, never as a whole.
- At most 40 grains sound at once, and grain starts are bounded by that.
- Loading a project or a memory unpacks on the main thread. The audio thread takes over a finished recording.

## The host

DriftOS saves the whole state of a plug-in, and looks through the plug-ins of all 16 tracks, whenever a plug-in says that
its state has changed. So it says so once for each control, when a drag on the panel ends, and never while it only plays.
Recordings are packed without loss, once for each FREEZE and not for each save, and one that was loaded is not packed
again. With the page closed there are no redraws, and in silence no calls at all. `tests/plugin_test.cpp` counts the calls.

## Rest

When nothing sounds and nothing can, the engine stands still and the plug-in tells the host to let it sleep. Echoes that
still go round while MIX is down count as sound. Turning a knob on a silent track does not wake it. It starts
afresh at the exact frame of the first sound or event, so a host that keeps calling it and one that does not get the same
output.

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
- Dense grains that are in step are turned down before the limiter. On the modules the limiter does that.
- SHAPE in SPECTRAL follows the level of the sound.
- SPECTRAL stays in tune and at its level when it is transposed or frozen.
- The spectral window keeps 4,096 points: 93 ms here, 128 ms at 32 kHz.
- After ten seconds without input the second module starts to play its waves. Here only an instrument track does that.
- With the waves frozen the second module starts no new grains at all. Here notes and SEED still do.
- The second module ignores a clock slower than one tick in four seconds. Here ticks further apart than the buffer is
  long are halved until they fit.
- An external clock faster than the grain rate is not followed at audio rate.
- PITCH moves in semitones, with FINE for cents.
