# ADR 0012: Multi-output instruments (drum kits) to Mixer inserts

Status: accepted (December 2026)

## Context

Drum plugins (Ragnar and the like) put each kit piece on its own output, so
the kick, snare, toms and overheads can each get their own processing. The
host used to turn on only a plugin's first stereo output, and the DAW-to-host
connection carried only one stereo pair. FL Studio routes each output to a
Mixer insert; we do the same.

## Decisions

- **Host.** plughost turns on every output a plugin reports: all CLAP audio
  output ports, or all VST3 output buses. Each keeps its own layout, mono or
  stereo. CLAP requires a buffer for every port, so outputs the DAW doesn't
  take are written to scratch memory and dropped. The host reports each
  output's name and channel count in an `outputs` line before `ok`. A mono
  output fills both channels.
- **Transport.** SharedAudio v3. An instrument's shared block (instrument
  slots only, so effects stay small) has room for 15 outputs after the main
  one, in two ExtraOutSlots after the block. Out slot n's extra outputs are
  in ExtraOutSlot n. The DAW passes the block's size to the host with its
  handle (`<handle>/<bytes>`). RemotePlugin's FIFO carries every channel of
  every output in one queue, so all outputs arrive exactly one block late
  together. This holds the same way for native hosts and the Wine bridge.
- **Model.** `Track::outputRoutes` is a list of `{output, name, bus}`, sorted
  by output, saved as `outputRoutes` in project format 10.
  - The main output stays the channel's normal output; an output with no
    route plays through it.
  - Every routing change is one undoable edit.
  - Removing a bus unroutes the outputs that went to it.
  - Changing the instrument (or replacing it with the sampler) clears the
    routes, because they belonged to the old plugin.
- **Mixer.** "Route outputs to inserts" is in the channel strip's
  right-click menu, the route menu and the command palette.
  - It adds one bus per unrouted output, named after the port ("Kick",
    "Snare", "OH"), in the channel's colour.
  - Each new bus goes where the channel goes, so a stem bus still catches
    the whole kit.
  - From then on each insert is an ordinary bus: inserts, sends, routing,
    stems.
  - The channel menu also routes outputs one at a time.
- **Engine.** A routed output skips the channel's insert chain and fader and
  goes straight to its bus or Master; the channel's mute still applies.
  Unrouted outputs are mixed into the main output before the channel's
  inserts. Each routed output is its own path in delay compensation, with
  only the instrument's latency. So a kit stays sample-aligned with itself
  and with the rest of the mix.
- **Stem export.** A multi-output instrument appears in every stem that one
  of its outputs feeds. Each stem's render silences whatever goes to other
  stems: the main output (`mainSilent`) or individual routed outputs
  (`silent`).
- **Wine bridge.** C++ objects with destructors must stay out of the host's
  audio-thread frame. Wine can't unwind through such a frame to our crash
  handler, so a plugin crash would hang the host silently instead of being
  reported. `RGSDAW_WINEDEBUG_TRACE=1` turns on Wine's exception log for the
  bridge, for when this needs looking into again.

## Testing

A test drum kit (CLAP) has a main output and 8 named outputs, mono and
stereo, with one pitch per piece. Tests cover:

- names over IPC;
- each piece on its own output with nothing dropped (pitch, level, length
  and energy), on native Linux, the Wine bridge and native Windows;
- engine routing, fallback, mute and alignment through latency;
- model edits, undo and the save/load round-trip;
- stems split by route.
