# ADR 0008: Plugin settings in the song

Status: accepted (December 2026)

## Context

Until now a song saved which plugin sat in each slot but not how it was set:
opening a song gave every plugin its default sound, and stem export rendered
with whatever the live session happened to have. A plugin's settings are an
opaque blob that only the plugin understands (CLAP `state` extension; VST3
`IComponent::getState`, plus the controller's state when the controller is a
separate object). They are often binary and can be megabytes.

## Decisions

- **Files beside project.json**, one per slot:
  `plugin-states/instrument-<track id>.state` and
  `plugin-states/insert-<slot id>.state`. Keyed by slot id, so turning a knob
  never rewrites project.json and the document model stays free of large
  blobs. Each file starts with a text header naming the plugin id; a file for
  a different plugin than the slot now holds is ignored.
- **Over the control socket as base64.** `state get` / `state set <base64>`,
  answered by `state data` / `state loaded` / `state error`. A song's saved
  settings ride on the `load` line, and the host restores them before it
  answers `ok`, so no block plays with defaults. The line reader handles
  multi-megabyte lines in linear time.
- **Changes count as unsaved work.** The host reports `changed` (polled every
  100 ms) when the plugin marks itself dirty (CLAP `state.mark_dirty`), asks
  for a parameter flush, reports a parameter value while processing, or its
  window edits a parameter (VST3 `IComponentHandler::performEdit`, which now
  also forwards the edit to the processor). Restoring settings is not a
  change.
- **Save reads every running plugin** (3 s timeout each). A plugin that has
  crashed or failed keeps the settings it was launched with, so a crash never
  loses a song's settings. Slots that are gone lose their files.
- **Undo keeps settings.** When a slot's host stops while the song stays open
  (the slot is deleted or given another plugin), its settings are kept in
  memory; undo relaunches it with them. Reloading a plugin reads its current
  settings first.
- Opening another song or starting a new one stops every host and forgets
  remembered settings.

## Consequences

- Stem export uses the live plugins, so it renders with the restored
  settings.
- A song folder copied with its `plugin-states/` keeps its sound on another
  machine that has the same plugins.
