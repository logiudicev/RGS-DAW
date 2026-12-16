# ADR 0002: The song format library lives in this repo

- Status: Accepted
- Date: 2026-12-16

## Context

One song per folder, with one manifest (song.json) describing its sections and
stems. The DAW writes it and Retro Game Studio reads the same format. If each
side had its own reader, the format would drift. A third repo just for the
format would add upkeep for a sole developer.

## Decision

- The format lives in `libs/songfile` in this repo, with its schema in
  `schemas/song.schema.json`.
- `libs/songfile` depends on nlohmann/json and nothing else from this repo, and
  builds on its own.
- Retro Game Studio consumes it through FetchContent with
  `SOURCE_SUBDIR libs/songfile`, pinned to a tag named `songfile-vX.Y.Z`.
- If the host project already provides `nlohmann_json::nlohmann_json` (Retro
  Game Studio does, through vcpkg), songfile links that target and does not
  download its own copy.
- Every manifest carries a `schemaVersion`. Readers accept older versions and
  reject newer ones with a clear message.

## Consequences

- One owner for the format; both programs read it through the same code.
- Format changes are released by tagging songfile, then bumping the tag in
  Retro Game Studio on purpose.
- songfile must never include anything from the rest of the DAW. A test build of
  songfile alone enforces this.
