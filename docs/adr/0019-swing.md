# 0019: Swing

Status: accepted (December 2026)

## Context

Straight 16th-note steps sound mechanical; most hip-hop, house and
beat-em-up music grooves on swung 16ths. FL Studio gives the step sequencer
one Swing knob on the Channel Rack, and each channel a "Swing mix" (default
100%) for how much of it the channel takes, so hats can swing while the
kick stays straight.

## Decision

- **One swing for the song** (`swing`, 0..1, on the Channel Rack's header,
  as in FL Studio) and a **swing mix per channel** (`swingMix`, 0..1,
  default 1, from the channel menu in 25% steps). Saved in the song file
  (format 14), and left out while straight.
- **FL Studio's scale:** 0% is straight, and 100% puts every second step
  (the offbeat 16ths) at the triplet position, a third of a step late. The
  delay is swing × swing mix × ⅓ step. A swung step still ends where the
  step does, so it never overlaps the next one.
- **Steps only.** Notes drawn in the Piano Roll aren't swung; their timing
  is what was drawn (quantize places them).
- It's worked out when the schedule is built, so song playback, a looped
  pattern, stem export, print and freeze all swing alike.

## Consequences

- Swing isn't automatable yet: it's one value for the song.
- Very short steps at 100% swing lose a third of their length.
