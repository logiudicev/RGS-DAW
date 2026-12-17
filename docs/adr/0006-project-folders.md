# ADR 0006: Project folders and project.json

- Status: Accepted
- Date: 2026-12-16

## Context

Recordings must never be lost, and a project has to be movable as one unit.

## Decision

- Every project is a folder: `project.json` plus `takes/` for recorded audio.
  Take paths in `project.json` are relative to the folder.
- Projects live in `~/Music/RGS-DAW/` by default (`RGSDAW_PROJECTS_DIR`
  overrides it, for tests and other setups).
- A new session gets a folder named `Untitled-<date>-<time>` as soon as it
  records. Save As renames that folder to the project's name, so takes
  recorded before the first save stay with the project. Save As on a project
  that already has a name copies the whole folder, keeping the original.
- `project.json` is versioned (`schemaVersion`), written atomically
  (temp file + rename), read strictly with every problem reported by path,
  and a file from a newer version is refused with one clear message.
- Unsaved changes show as "(unsaved)" in the header and "*" in the window
  title. New, Open, Quit and the close button ask for a second press within
  3 seconds before discarding unsaved work.
- The project name is file-level metadata: renaming through Save As is not an
  undo step. Everything inside the document still is.

## Consequences

- Untitled folders that were recorded into but never saved stay on disk (the
  audio is kept rather than deleted); they are easy to spot by name.
- Plugin paths are stored as absolute paths for now; a project moved to a
  machine with plugins installed elsewhere will show them as failed.

## Format history

- **6**: Mixer insert chains. Channels, buses and Master each have up to ten
  insert slots (`inserts`, `masterInserts`), each holding one of our own
  effects (`effect` + only the `params` changed from their defaults) or a
  plugin (`plugin`), with `bypass`. Slot ids are unique in the project
  (`nextInsertId`) so a slot keeps its id when moved. A format 5 channel's
  single `plugin` loads as the first slot of its chain and saves as format 6.
- **7**: Sampler channels. A channel may hold `sampler: {sample, params}`
  instead of a plugin `instrument` (never both). Samples added from a library
  are copied into the song's `samples/` folder so the song stays
  self-contained; an absolute path is accepted only if that copy failed.
- **8**: Stem export. `sections` (name, kind, tags, beat range) marked on the
  Playlist, a bus's `stem` (drums, guitars, bass, leads, vocals; one bus per
  stem), and an optional `songId` (else the name in kebab-case). See ADR 0007.
