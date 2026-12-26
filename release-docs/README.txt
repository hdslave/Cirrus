hdslave Cirrus 0.1.0
====================

A granular texture effect: it records the last seconds of a track and
plays them back as grains, echoes, loops, stretched sound or a smeared
spectrum. Everything runs at the SP-16's full 44.1 kHz.

Installing
  Unzip this file on your computer. On the USB stick you start your
  host app from, open the Plugins folder (make it at the root of the
  stick if there is none) and drag these two into it:

    Cirrus.clap
    Cirrus   (a folder: this file is in its docs folder)

  If the computer asks, replace the older copies of these two. Eject
  the stick before you pull it out.

  To remove Cirrus, delete Cirrus.clap and the Cirrus folder.

First steps
  Put Cirrus in a track's effect slot and play a loop. Drag on the
  large picture: across is TIME, how far back grains start, and up is
  SIZE, how long they are. DENSITY sets how many there are: the middle
  is silence, left is a regular stream, right a random one.
  Tap FREEZE to stop recording and keep playing what is there.

Modes
  GRAIN     Grains of any length. Small SIZE plays backwards. SIZE all
            the way up turns into the delay.
  DELAY     Echoes. DENSITY sets the time, or a ratio of the beat with
            CLOCK. While frozen, TIME picks the slice that repeats.
  SWARM     Up to 40 overlapping grains.
  STRETCH   Changes pitch and speed separately.
  LOOP      A delay with pitch. While frozen, SIZE is the loop.
  SPECTRAL  Smears, warps and freezes the spectrum.

Buttons
  FREEZE    Stop and start recording. The hardware selector's push
            does the same, and turning it changes the pitch.
  SEED      Plays a grain now. Hold it for a burst.
  FREE / CLOCK / HAND
            Where grains come from: their own rate, the song, or you.
  STORE     Then tap 1-4 to keep the recording there. Tap a number to
            play it again. Tap STORE twice, then a number, to clear it.
  The tabs at the bottom choose what the six encoders do.

Playing it with notes
  Load Cirrus on a PLUGIN track and it plays its own waves from the
  pads. When sound arrives on the live INPUT it records that, and the
  pads play it. After ten seconds without any it goes back to the
  waves. C4 (note 60) is the pitch of the recording.
  STOP lets the notes ring out. A second STOP silences everything at
  once, FREEZE as well. The next note, SEED or PLAY brings back what
  is frozen. In an effect slot this takes a DriftOS newer than
  0.0.7. Up to 0.0.7 Cirrus rings out there.

Good to know
  A frozen recording and the four memories are saved with the project.
  Each can add up to 2.8 MB to it.

Status
  Played on an SP-16 running DriftOS. Automated checks also ran on a
  desktop computer and an emulated Cortex-A9.

Licences are in LICENSES.txt.
