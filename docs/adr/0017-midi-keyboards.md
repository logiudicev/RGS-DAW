# 0017: MIDI keyboards

Status: accepted (December 2026)

## Context

Producers play parts in on a keyboard. The DAW had no MIDI input: notes
could only be drawn. The audio backends load libjack and libasound with
dlopen, so the build needs neither's development files and the app still
starts without them. A MIDI library such as RtMidi links them at build
time, which would break that.

## Decision

- **Input comes from JACK MIDI,** in the existing dlopen'd JACK backend:
  `jack_midi_get_event_count` and `jack_midi_event_get` are optional
  symbols (without them there's no MIDI, and audio still works). The
  backend registers a `midi_in` port and connects every physical MIDI
  output to it, as FL Studio turns on all controllers. A watcher thread
  connects keyboards plugged in later within two seconds, even while the
  app is idle and not drawing. On Arch with PipeWire, every hardware MIDI
  device appears as a JACK MIDI port, so this covers USB keyboards and
  controllers.
- **Notes are read in the audio callback,** before the mix runs: a key plays
  in the same period it arrives, with no added latency. They go to the
  engine's live target, the selected channel, which the app sets every frame.
  - A plugin instrument or sampler gets note on/off events at frame 0 of
    the block.
  - A built-in voice channel plays the note on a pool of 32 voices on their
    own clock, so it plays while stopped too, chords included. An audio
    input channel ignores notes.
  - Held keys and sounding voices count as busy, so the idle skip (see below)
    never swallows a note.
- **Recording.** With a keyboard connected and a channel selected that can
  play notes, Record (Ctrl+R) works with no armed audio channel, and records
  notes only. With armed channels too, it records both. While recording,
  each key's press and release are kept with their song position, to the
  frame within the block. At stop, `NotesFromRecording` turns them into
  notes in the selected pattern:
  - Notes are placed relative to where recording began and wrapped by the
    pattern's length, so loop passes overdub.
  - Length runs from press to release. A key held across the loop point
    keeps its whole length, and one still down at stop ends there.
  - Each recorded channel gets one undo step.

## Also in this work

- **Metronome:** a click on every beat, the bar's first higher. It lines up
  with what's heard (after the mix's latency), stays out of the meters and
  the master volume, and is never in renders. It's on the toolbar and
  Ctrl+M, and saved in settings.
- **Idle:** after a second of silence with nothing playing, previewing,
  clicking, armed, monitored or held, the engine skips its graph.
  `RGSDAW_NO_IDLE=1` turns this off.

## Not yet

- MIDI input on ALSA-only setups (no JACK or PipeWire), on macOS (CoreMIDI)
  and on Windows (WinMM). Each needs its own small reader feeding
  `Engine::MidiNote`.
- Choosing which keyboards play: all of them do.
- Sustain pedal, pitch bend and controllers: only note on/off is read.
- Recording in song mode places notes in the selected pattern, not on the
  Playlist where they were played.
