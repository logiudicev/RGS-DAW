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

## Implementation notes (Windows bridge, 2026-12-17)

- `plughost-win` is plughost's own sources built with winegcc as a Winelib
  program (`bridge/CMakeLists.txt`, pulled in by `cmake/WineBridge.cmake`).
  It is written from scratch; no yabridge code.
- **Pinned Wine: 9.0** (`kPinnedWineVersion`). The DAW refuses another version
  unless `RGSDAW_WINE_ANY_VERSION=1`. For development and CI this is Ubuntu
  24.04's `wine64` 9.0 package; the shipped DAW will carry its own build in
  `lib/rgs-daw/wine`.
- What differs from the Linux host is in `apps/plughost/Platform.h`:
  `Platform_posix.cpp` and `Platform_win32.cpp`. Loading uses `LoadLibraryW`
  with the plugin's `Z:\` path. The audio thread is created with
  `CreateThread`, because Windows code needs a thread Wine made. A crash
  ends the process with SIGSEGV (the default action is put back first, so
  Wine shows no crash dialog). VST3 modules load through
  `Vst3Module_wine.cpp`, which replaces the SDK's `module_linux.cpp`.
- Everything else is the same POSIX code (memfd, futexes, socket, protocol).
  The DAW starts `wine64 plughost-win.exe.so --host 3 4`, and Wine keeps the
  inherited descriptors.
- **ABI.** winegcc defines `_WIN32`, so CLAP's `CLAP_ABI` and VST3's
  `PLUGIN_API` become `ms_abi`. Every host callback a plugin calls must be
  declared with them; the compiler rejects a mismatch. VST3's `int32` is
  `int32_t`, so Windows' 32-bit `long` doesn't matter.
- **Rules for bridge code.** No `std::filesystem`: with `_WIN32` defined,
  libstdc++'s headers lay `path` out the Windows way, while the linked
  library is the Linux one, which corrupts the heap. Leave out the SDK's
  `base/` string utilities: they assume MSVC's runtime and a 2-byte
  `wchar_t`, and the host needs none of them. `bridge/WineBuildFixes.h`
  holds the remaining SDK settings.
- **Prefix.** The DAW uses its own prefix (`$XDG_DATA_HOME/rgs-daw/wine`, or
  `$RGSDAW_WINEPREFIX`), never the user's. It is created once with
  `wineboot --init`, followed by `wineserver -w`, before scanning. Mono and
  Gecko prompts are disabled. Windows plugins are found in
  `C:\Program Files\Common Files\CLAP` and `...\VST3` inside it, and in
  `$RGSDAW_WIN_PLUGIN_PATH`.
- Wine crashes at start if `/run/user/<uid>` is missing (a desktop login
  creates it). The DAW checks for it and says so instead.
- Windows test plugins are cross-built with MinGW-w64 and tested under Wine
  in `tests/plugins/TestWindowsBridge.cpp`: scanning, effects, instruments
  (CLAP, MIDI-only CLAP, VST3) and crashes.
- **Editor windows** (2026-12-17). The window a plugin embeds into is
  `EditorWindow` in `Platform.h`: an SDL/X11 window on Linux, a Win32 window
  under Wine (CLAP API `win32`, VST3 `HWND`), which Wine shows as an X11
  window. The host loop pumps its events every 16 ms while it's open; under
  Wine that's `PeekMessage` for every window of the main thread, the
  plugin's child windows included. Closing it (the window manager's
  `WM_DELETE_WINDOW`, which Wine turns into `WM_CLOSE`) closes the editor and
  tells the DAW. The Windows test synths have a painted Win32 view, and the
  tests open, close and reopen it on the X display.
- Fixed with that: closing a CLAP plugin's embedded editor window did
  nothing (only VST3 listened for it). Linux CLAP plugins had the same bug.
- Not yet: the bundled Wine build, a known-good list of real Windows plugins,
  and a test GUI for the Linux test plugins (the Linux editor path is still
  untested against a real GUI).

## Implementation notes (bundled Wine, 2026-12-17)

- The Linux package ships its own Wine (`packaging/bundle-wine.sh`): the
  build machine's distribution Wine (9.0 on Ubuntu 24.04), 64-bit parts only,
  in `usr/share/rgs-daw/wine/` inside the AppImage. It's not under `usr/lib`,
  so linuxdeploy leaves Wine's own files alone.
- Wine's layout is kept relative (`lib/wine/wine64` loads
  `../x86_64-linux-gnu/wine/x86_64-unix/ntdll.so`). Debian's `wineserver`
  wrapper, which names `/usr/lib/wine`, is replaced with one that runs the
  `wineserver64` next to it.
- The DAW looks for Wine in `$RGSDAW_WINE`, then the bundled copy, then
  `/usr/lib/wine/wine64` (development).
- Checked with the system's Wine moved away: the bridge tests (11) pass on
  the bundled copy, and the AppDir's copy scans the Windows test plugins.
  The release workflow repeats that check on the built AppImage.
- It adds about 700 MB to the AppDir before compression, nearly all of it
  Wine's Windows DLLs.
- Building Wine ourselves from a pinned source tag is still possible later,
  if the distribution's build ever falls short.
