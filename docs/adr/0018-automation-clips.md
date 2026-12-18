# 0018: Automation clips

Status: accepted (December 2026)

## Context

A mix moves: a pad swells into a chorus, a filter opens, a bus drops for a
breakdown. FL Studio does this with automation clips: right-click a
control, "Create automation clip", and a clip with a curve appears on the
Playlist, where it's moved, sliced and copied like any other clip. Until
now the DAW's faders, pans and effect knobs held one value for the whole
song.

## Decision

- **A third Playlist clip kind,** `automation`, saved in the song file
  (format 13) as `{"target", "id", "param", "points": [[beat, value], ...]}`.
  It moves a channel's or bus's volume or pan, Master volume, a built-in
  effect's parameter (by its stable id), or a plugin's parameter: an insert
  plugin's (`effect-param`) or a channel's plugin instrument's
  (`instrument-param`), by its CLAP param id or VST3 ParamID.
- **Points store the control's 0..1 position,** not dB or Hz. A volume clip
  follows the fader's travel (`model/FaderLaw.h`, held to the UI's fader by
  a unit test), a frequency follows the knob's log curve, a choice steps. So
  a clip sounds just as moving the control would, and the curve on the
  Playlist looks like the control's motion.
- **Between points the curve is straight; a clip holds its end values.**
  Before a target's first clip its own Mixer or knob value plays; between
  two clips the earlier clip's last value holds and then steps; where clips
  overlap, the later one wins, and an earlier clip carries on after a later
  one inside it. A muted clip moves nothing.
- **The engine gets one lane per target** (`RenderGraph::automation`):
  points on song frames, in the target's own units. Curved stretches
  (volume, log parameters) get extra points every ~5 ms, so the engine only
  interpolates straight lines. It sets each target at the playhead at least
  every 128 frames, before the chunk renders; faders, pans and Master ramp
  across the chunk as before, so nothing clicks. Built-in effects take the
  value through `InsertProcessor::SetAutomatedParam` (their parameters are
  atomics). No locks or allocation on the audio thread.
- **Song mode only,** as in FL Studio: a looped pattern plays the controls'
  own values. Song playback, stem export and print all add the lanes. Print
  renders pre-fader, so it keeps only effect lanes (and pan when freezing
  bakes pan in). A frozen channel's fader automation still plays live; its
  pan automation is in its audio.
- **The UI:**
  - Right-click a Mixer fader or pan, a Channel Rack volume or pan knob, or a
    built-in effect's knob → "Create automation clip". The clip is flat at
    the control's current value, on the Playlist track below the last used
    one, over the loop (if on) or the song, and gets selected and scrolled
    into view. "Select its automation clips" finds existing ones.
  - On the Playlist (Draw, Paint and Select tools), drag a point to move it
    (snapped on the song grid; Alt: free), double-click to add one, and
    right-click one to delete it. The tooltip gives the value in the
    control's units. On automation clips, only the title bar resizes, so the
    end point on the clip's edge stays draggable. Dragging elsewhere moves
    the clip.
  - While the song plays (or the playhead sits in it), faders, knobs and
    readouts show the automated value, as FL Studio's do.

- **Plugin parameters cross to the host process with the audio.** After
  loading, plughost lists the plugin's automatable parameters (`param` lines
  before `ok`: id, name, default, value, steps; values normalized 0..1, CLAP's
  ranges mapped onto that). Each block in shared memory carries up to 64
  parameter events next to its notes (format 4); the host turns them into
  CLAP param-value events (merged with notes in frame order) or VST3
  parameter changes, and tells a VST3 controller so its window follows. A
  lane only sends when its value changes, and leaves a plugin's parameter
  alone before its first clip (the plugin keeps its own value until then).
  Automation that meets a late host waits for the next block that goes out.
- **"Last tweaked", as in FL Studio:** a parameter moved in a plugin's own
  window (CLAP output param events, VST3 performEdit or output changes) comes
  back as `touched <index> <value>`; the status bar names it and the command
  "Create automation clip for the last tweaked plugin parameter" (Ctrl+K)
  makes its clip. A plugin slot's right-click menu and the channel menu (for
  a plugin instrument) also list every parameter under "Automate a
  parameter...". Plugin clips are named "Cutoff (Synth)".

## Consequences

- Moving an automated fader by hand has no lasting effect while its clip
  covers the playhead: the clip sets it again each block. Its tooltip says
  it's automated.
- A clip whose target is removed stays on the Playlist, labelled "(gone)",
  and does nothing; undo brings the target back and the clip works again.
- A plugin's parameters are known once it's running: a clip on a plugin
  that's missing, blocked or crashed keeps its points and does nothing, and
  the graph picks its lanes up when the plugin starts.
- A plugin that renumbers or renames its parameters between versions breaks
  its clips' ids, as it would its own saved settings.
- Sampler parameters aren't automatable yet.
