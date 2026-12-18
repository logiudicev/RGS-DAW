# 0016: Freezing channels

Status: accepted (December 2026)

## Context

The plan's project check wants an option to "freeze those tracks to audio
first on the machine where they work", so a song opens on a machine without
some of its plugins. Freezing also frees the CPU a heavy instrument or amp
takes. FL Studio, Reaper and others do the same.

## Decision

- **Freeze (render to audio)** is on the channel menu, in the Mixer and the
  Channel Rack. It renders everything the channel plays in the song (notes
  through its instrument, its audio clips) through its effects, on a worker
  thread with the live plugins, as print and stem export do.
  - The render starts 50 ms before the first event. Playback fades a clip in
    over its first few milliseconds, and that fade should land on silence,
    not on an attack. It runs until the tail dies away.
  - **Pan is baked in, the fader is not.** Pan is applied after the effects,
    with a pan law that depends on whether the source is mono. So a frozen
    file run through the pan stage again wouldn't sound the same. A frozen
    channel's node sets `panBaked`: no pan law or balance, unity. Fader,
    mute and sends stay live. To change the pan, unfreeze.
  - Per-section plugin snapshots switch during the render. Each plugin
    switches when its own input crosses a section line (an effect fed by a
    late instrument switches later). Blocks can't be split, because bridged
    plugins need every block the same size, so a switch lands within half a
    block of the line (about 11 ms at 48 kHz). Stem export stays exact,
    since it renders each section separately.
- The model keeps `Track::frozen {file, startBeat, lengthBeats}` (project
  format 12). The instrument, effects and their settings all stay.
  - A frozen channel's only take is its frozen file (`TakesOf`).
  - In song mode it schedules one region of it. In pattern mode it plays
    nothing, because the freeze is of the arrangement.
  - It's disarmed, doesn't monitor, and records nothing.
  - Its plugin hosts stop, and its settings are kept in memory and saved.
  - Unfreezing starts them again with those settings.
- The plugin check on opening a project skips frozen channels. For a missing
  plugin on an unfrozen channel it suggests freezing it where it's installed.
- A multi-output instrument whose outputs are routed to inserts can't be
  frozen yet. Its extra outputs would be lost, so the freeze refuses and
  says why.

## Found along the way

- Saving wrote only running plugins' settings and deleted the other state
  files. A plugin missing on this machine or blocked therefore lost its
  settings when the song was saved. Saving now covers every plugin slot in
  the song (`StatesToSave`).
- Renders (stem export, print, freeze) ended a tail after 0.2 s below the
  silence level. That can fall in the gap between two delay echoes. A
  render now waits as long as the longest tail any effect reports (up to
  the 10 s cap). Only render time is spent on it, because the quiet end
  isn't kept.
- Renders stopped the transport at the end of the last note, cutting the
  built-in voice's release. They now run on through the tail.

## Checked

- Offline, a song with a frozen channel matches the live song to −93.8 dB
  while the frozen audio plays: only the 5 ms fade at the file's end, at
  −80 dBFS, differs. Past the end of the file, only the tail below the
  silence level is missing.
- In the app, Snapshot Test's Lead (synth + gain with a Breakdown snapshot)
  played frozen at the same −15.1 / −27.1 dB as live. Its two plugin hosts
  stopped, the song saved and reopened frozen with no hosts, and unfreezing
  brought the hosts and their settings back.

## Consequences

- Changing the tempo after freezing moves the frozen audio's start (it's
  kept in beats) but not its speed. Unfreeze and freeze again after a tempo
  change.
- Edits to a frozen channel's notes or effects take effect when it's
  unfrozen.
