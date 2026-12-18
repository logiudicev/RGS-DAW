# 0015: Reamp printing and doubles

Status: accepted (December 2026)

## Context

The plan asks for guitar helpers: route a DI track through amp plugins and
print it, and help with double-tracking. Printing frees the CPU an amp sim
takes and fixes the sound before mixing. Keeping the DI means the amp can
still change later.

## Decision

- **Print through effects** (channel menu, in the Mixer and the Channel Rack)
  renders the channel's unmuted audio clips through its insert chain only, on
  a worker thread with the live plugins, the same way stem export does
  (`RenderSources` / `HandPluginsToRender` are shared).
  - The print is **pre-fader**: no fader, pan, sends, buses or Master. The
    printed channel copies the source's fader, pan, sends, output and colour,
    so playing the print matches playing the chain (checked live: −27.07
    against −27.08 dB, the same length).
  - It starts exactly at the first clip. The chain's latency (a bridged
    plugin's block) is taken off the front.
  - It runs until the chain's tail dies away (up to 10 s), and the printed
    clip covers the tail, so a delay or room rings on as it did live.
  - It's written as 32-bit float stereo to `takes/<channel>-print-<time>.wav`.
    One undoable step adds the printed channel right after the source and
    places the clip on the first free lane below the source's clips. The DI is
    muted, and keeps its effects and its armed state off.
- **Add a double** copies the channel's input, effects (with new slot ids),
  sends and output into "<name> double". The double has no take and is armed
  for the next pass. The pair is spread to ±0.8, or the double mirrors the
  source's pan if the source is already off centre. Plugin effects start with
  the source's current settings.

## Consequences

- A printed mono DI comes out stereo, with the centre pan law in the file.
  Its channel plays it at centre with no further loss, so the level matches.
- The print bakes in the clip-start de-click fade. Playing the printed clip
  fades in again over the same few milliseconds, which can't be heard.
- Instruments aren't printed by this action: it's for audio clips. Freezing
  instrument channels is separate work.
