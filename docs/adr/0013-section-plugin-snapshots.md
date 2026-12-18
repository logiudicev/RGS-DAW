# 0013: Per-section plugin snapshots

Status: accepted (December 2026)

## Context

A breakdown often wants different amp or effect settings than the verse
around it. Automation lanes can do that, but for a whole-section change they
are a lot of drawing for one switch, and many plugins expose only part of
their state as parameters. FL Studio users get this with preset switching;
we want the same idea tied to song sections, because sections are what the
game reads (one stem set per section).

## Decision

- A song section can hold a **snapshot** of any plugin slot: an instrument
  (`{"instrument": trackId}`) or an insert (`{"insert": insertId}`).
  `SongSection::snapshots` is a sorted list; the project format is 11.
- The snapshot's bytes are the plugin's own saved state (the same blob as
  ADR 0008), stored next to the base state as
  `plugin-states/section-<sectionId>-<slot>.state`. The project file only
  lists which slots have one.
- `SnapshotSwitcher` (apps/daw/song/Snapshots.*) decides what each plugin
  should be showing. In song mode, when the playhead enters a section, each
  slot loads that section's snapshot if it has one, otherwise the base state.
  Switching happens on the UI thread through the normal state load, so the
  audio thread never sees a partial state.
- The switcher remembers the base state before the first switch, and saving
  writes the base state, never a section's state, as `insert-N.state` /
  `instrument-N.state`.
- Stem export loads each section's states before that section renders, then
  puts every plugin back the way it was (an RAII guard, so a failed export
  restores too).
- Adding, updating and removing a snapshot are undoable edits. Removing a
  plugin or a section drops its snapshots; the writer skips slots that no
  longer exist, and the reader rejects a slot listed twice or one with no
  plugin.
- The section bar shows a small `S<n>` badge, and its tooltip names the
  plugins.

## Consequences

- A state load is not sample-accurate: a switch lands within a UI frame of the
  boundary while playing live. Export is exact, because each section renders
  on its own with its states loaded first. Anything that has to change mid-bar
  stays automation.
- Plugins with slow state loads (big sample libraries) may glitch at a live
  switch. That's acceptable for a writing tool. The stems the game uses are
  rendered offline and aren't affected.
- Pattern mode never switches; it always plays the base state.
