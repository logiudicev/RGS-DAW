# ADR 0007: Stem export

Status: accepted (December 2026)

## Context

The game engine (Retro Game Studio) plays songs from a song folder: a
`song.json` manifest (libs/songfile, ADR 0002) and per-section stems. The
plan asks for a one-step export: sections rendered with their reverb tails,
through a fixed bus layout, without the master limiter, into a set folder
layout:

    <music>/songs/<song-id>/song.json
    <music>/songs/<song-id>/stems/<section-id>/<stem>.wav
    <music>/songs/<song-id>/source/daw-project.txt

## Decisions

- **Format: 32-bit float WAV at the session's rate.** The engine plays audio
  through miniaudio, which reads WAV natively (Ogg needs an extra decoder).
  Float keeps the overs an unlimited stem may have. Revisit if the engine
  settles on another format.
- **Sections are marked on the Playlist** (name, kind, tags, range). Their
  manifest ids are the names in kebab-case, made unique.
- **Stems are buses.** A bus can be one of the fixed stems; a channel exports
  as the stem of the first stem bus its output reaches. Each stem renders with
  only its own channels playing; sends still reach shared buses, so a shared
  reverb returns only that stem's sends. Channels that reach no stem bus are
  left out, with a warning.
- **Mastering:** Master's limiter is skipped on export; its other inserts and
  its fader stay. The engine limits whatever combination plays.
- **Sections end with their tails.** Notes that sound inside a section play,
  cut at its end; a note held over the section line from before is struck
  again at the section's start (if at least 30 ms of it is left), so pads
  carry into the next section. Audio inside it plays. Each render runs past
  the end until the stem falls below -80 dBFS (at most 10 s). All stems of a
  section share one length: the section plus its longest tail. A stem silent
  through a section is neither written nor listed.
- **Fresh processors per render** for our effects and samplers. Plugins
  render through the live instances (with their current settings, ADR 0008),
  which the live graph lets go of during the export; a 1 s silent pre-roll
  settles them. Renders run in fixed blocks, wait for plugins before each
  block, and drop the mix's latency from the front (ADR 0009).
- **Loudness and vocal phrases** go in the manifest per section: integrated
  loudness and true peak (BS.1770, the shared meter in libs/songfile) of all
  its stems together, and the bars of the vocal stem that are sung (50 ms
  windows within 30 dB of its loudest, at least 15% of a bar), grouped into
  phrases. The export window shows both.
- **All or nothing on disk:** stems render into `.stems-staging`, which
  replaces `stems/` only when everything rendered; `song.json` is written
  last, atomically. Cancelling or failing leaves the old export untouched.
- The live graph and the export both build their mixer graph with one
  function (apps/daw/render/MixGraph), so an export routes as the session
  sounds.
- **The music folder's index.** After an export into `<music>/songs/<id>`,
  the music folder is scanned and `<music>/library.json` rewritten
  (libs/songfile/MusicLibrary): every song by ID with its folder and section
  IDs, rebuilt from the manifests (which stay the truth). The scan's findings
  about this song (bad links, tempo or key mismatches, duplicate IDs) come
  back as export warnings.
