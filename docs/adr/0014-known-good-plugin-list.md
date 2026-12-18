# 0014: Known-good plugin list

Status: accepted (December 2026)

## Context

ADR 0003 promised a known-good plugin list: a status per plugin that you set
once and the DAW remembers, kept in the config folder so it travels between
machines, plus a check when a project opens. It also gates Wine upgrades
(a new Wine goes in only after it passes the list).

## Decision

- `model::PluginStatusList` (libs/model/PluginStatus.h) holds one entry per
  plugin, **keyed by plugin id**, because paths differ between machines (a
  Windows plugin's path under Wine is not its path on Windows). Each entry has
  a status (untested, works, works with notes, crashes, blocked), a note, and
  the plugin's name for people reading the file.
- The file is `plugin-status.json` next to `settings.json`. It's written
  through a temporary file. An entry that is untested with no note is dropped,
  so the file only holds what you've decided. A file that can't be read is
  reported and left alone: the DAW won't overwrite something you edited by hand.
- **Blocked** means never started. The slot keeps its settings, so unblocking
  (or opening the project on a machine where it works) brings the plugin back
  as it was. A blocked insert is skipped and the sound passes through; a
  blocked instrument's channel is silent.
- **Crashes** is a warning only: the plugin still loads, because crash
  handling (ADR 0003) already keeps the rest playing.
- In the browser, the dot beside a plugin shows its status (green, amber,
  red), the tooltip shows the note, and right-click sets either.
- When a project opens (after the plugin scan is done, and half a second later
  so a double-click doesn't close it), any plugin it uses that is missing,
  blocked or marked as crashing is listed. Choosing an entry selects that
  channel or Mixer strip.

## Not done yet

- "Run alone" from the plan is not a setting, because every plugin already
  runs in its own host process. It will be added if chains ever share a process.
- Freezing a track to audio on the machine where its plugins work, offered from
  the project check, waits on track freeze itself.

## Consequences

- Two plugins with the same id in different formats (a CLAP and a VST3 build)
  share an entry. In practice they're the same product and behave alike.
- Missing is judged by the scan: a plugin counts as installed if any scanned
  file has its id.
