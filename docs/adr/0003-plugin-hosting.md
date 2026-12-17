# ADR 0003: Plugin hosting

- Status: Accepted
- Date: 2026-12-16

## Context

Third-party plugins are the main crash risk in any DAW, and many of the
plugins in use are Windows-only. On Linux, embedding a window that belongs to
another process does not work on Wayland, and most plugin GUIs need X11.

## Decision

- **Out of process.** Plugins never run inside the DAW. By default each track's
  plugin chain runs in one `plughost` process; a plugin can be set to run alone.
- **Shared-memory audio.** Audio and events cross between processes through
  lock-free ring buffers in shared memory, adding one block of latency per hop,
  reported to the host so delay compensation stays correct.
- **Crash handling.** If a host process dies, the DAW mutes that slot, names the
  plugin and offers a one-key reload. Every other track keeps playing.
- **Floating plugin windows.** Each plugin window is a top-level window owned by
  its host process, as in FL Studio. No cross-process embedding.
- **Formats.** CLAP first (plain C API, thread rules written down), then VST3.
  LV2 optional later. VST2 decided later. AU not supported.
- **Scanning** runs in `plughost --scan` with a timeout, never at startup, and
  results are cached by file path and modified time.
- **Windows plugins** load through our own bridge: a Winelib host built with
  winegcc against one pinned, tested Wine build shipped with the DAW, never the
  system Wine. It is written from scratch. yabridge is GPL-3.0, so its design
  may be studied but none of its code is copied.

## Consequences

- One misbehaving plugin cannot end a session.
- Each process hop costs one block of latency.
- A new Wine version goes in only after it passes the known-good plugin list.
- Copy-protected plugins (iLok, iZotope) may never work under Wine.

## Implementation notes (VST3, 2026-12-16)

- `plughost` is split by format behind one `PluginInstance` interface:
  `ClapInstance.cpp` and `Vst3Instance.cpp`. The control protocol and shared
  memory block are the same for both, so the DAW side did not change.
- `HostLoop` is plughost's main thread: one `poll` over the control socket and
  any fds the plugin registers, plugin timers, work posted from other threads,
  and the editor window. CLAP's timer and fd extensions and VST3's
  `Linux::IRunLoop` both map onto it.
- VST3 plugins are found as `*.vst3` bundle folders in `$VST3_PATH`, `~/.vst3`,
  `/usr/lib/vst3` and `/usr/local/lib/vst3`. The scan cache stamps the binary
  inside the bundle (`Contents/x86_64-linux/<name>.so`), not the folder.
- A VST3 plugin's id is its class UID as 32 hex digits. Only classes in the
  "Audio Module Class" category are listed.
- Both single-component and split component/controller plugins are supported;
  for split ones the host connects them with `ConnectionProxy` and copies the
  component's state to the controller on load.
- Buses are set to stereo; the plugin needs a stereo main output. A main input
  is optional (instruments), mono or stereo.
- Editors embed into a top-level X11 window owned by plughost
  (`kPlatformTypeX11EmbedWindowID`). This is the same "window owned by the
  host process" rule as above. Not yet tested against a real plugin GUI.
- Not yet: parameters and automation, MIDI/note events, plugin state saved in
  the project, sidechain buses.
