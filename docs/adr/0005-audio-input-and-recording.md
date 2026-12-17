# ADR 0005: Audio input and recording

- Status: Accepted
- Date: 2026-12-16

## Context

Recording vocals and guitars from a MOTU M4 on Arch Linux, which runs
PipeWire. Requirements: detect the M4 and list its inputs, mono tracks on
input 1 or 2 that play back centred, stereo tracks on inputs 1+2, a pan
control defaulting to centre, an input meter before recording, and low-latency
input monitoring with an on/off toggle.

## Decision

- **Backends, tried in order:** the JACK API, then ALSA.
  - On PipeWire systems libjack is PipeWire's own (pipewire-jack), so our
    client runs directly in PipeWire's graph with PipeWire's latency. On
    systems with jack2 the same code talks to jack2. The status bar says which
    ("PipeWire (JACK API)" or "JACK").
  - ALSA is the fallback when neither server is running. It opens the card
    through `plughw`, so ALSA converts format and channel count: we read
    inputs 1 and 2 and write 2 outputs, whatever the card's native layout.
  - No separate native PipeWire backend for now: it would be a second code
    path with no latency gain, and its ports need a session manager to link.
    Revisit if pipewire-jack ever falls short.
- **Inputs:** the JACK client always has 8 input ports. Choosing an input
  device only changes which hardware ports connect to them, so the audio
  thread never sees the port list change. The M4 is picked by default when
  connected (matched by name: "M4", "MOTU M4", ALSA card "M4").
- **Mono and stereo tracks:** a track's source is a test tone, a mono input
  (input 1 or input 2), or stereo (inputs 1+2).
- **Pan:** mono sources use a constant-power pan law; centre puts the same
  signal on both speakers at -3 dB each (0.7071), so a mono track is never
  only on the left. Stereo sources use balance; centre is unity on both.
  Default pan is centre.
- **Monitoring:** happens inside the audio callback (input in, output out in
  the same block), so it adds no latency beyond the device's own buffer. It
  works while the transport is stopped. A plugin on a monitored track adds
  its one block (ADR 0003).
- **Input meters:** measured on every block for every input; shown for a
  track while it is armed or monitoring.
- **Recording:** armed input tracks record while the transport records. The
  audio thread writes into a lock-free ring per track (4 seconds deep); a disk
  thread drains the rings into 32-bit float WAV files every 10 ms. Dropped
  samples (disk too slow) are counted and reported. Takes are saved in the
  project folder's `takes/` (ADR 0006), referenced by relative path. A take is an undoable change to the
  track; undo never deletes the file.
- **Playback of takes:** streamed from disk (`TakeStream.h`) and played in
  time with the transport while the track is not armed.

## Consequences

- Recording latency compensation: each take is moved earlier by the device's
  round-trip latency (input + output), so it lines up with the playback the
  performer heard. JACK and PipeWire report it through the port latency API;
  ALSA uses an estimate (one capture period plus the playback lead), which
  doesn't include converter and USB delays. A loopback measurement can
  refine this later.
- **Disk streaming** (2026-12-17). Opening a take reads only its header.
  The file is read in chunks of 32768 frames on a disk thread
  (`TakeStreamer`). The audio thread copies from loaded chunks through atomic
  pointers: no disk access, no locks, no allocation. A chunk that isn't
  loaded plays as silence and counts as a miss, which the DAW reports
  ("The disk couldn't keep up"). The streamer keeps loaded the start of every
  clip (1.5 s) and the next 4 s from the transport, following the loop; at
  most 256 MB is kept in all, beyond which chunks nothing needs soon are
  freed. A freed chunk is deleted only after every audio-thread read that
  might hold it has finished. Before the transport starts, the DAW loads the
  first second from the start position (`Prime`). Waveforms come from a
  min/max summary computed once per take on the disk thread. A seek while
  playing can leave a gap of up to about 10 ms, until the disk thread
  catches up.
- The real-M4 check (`hardware_m4_record`) needs the hardware and a person
  making sound, so it runs only with `RGSDAW_HARDWARE_TESTS=1`
  (docs/HARDWARE-TESTING.md). Everything else is covered by unit tests, a
  real-JACK recording test with a simulated microphone, and an ALSA test on
  ALSA's null device.
