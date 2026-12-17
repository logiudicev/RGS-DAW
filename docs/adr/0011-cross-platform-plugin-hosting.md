# ADR 0011: Plugin hosting on Linux, Windows and macOS

Status: accepted (December 2026). Windows built and tested, macOS in progress.

## Context

RGS-DAW runs on Linux, Windows and macOS. Each one hosts CLAP and VST3
plugins in a separate `plughost` process (ADR 0003), so a plugin crash never
takes the DAW down. Until now the DAW-to-host connection used Linux-only
pieces: memfd shared memory, futexes, pipes passed as file descriptors 3+,
and `posix_spawn`. The Wine bridge is only for running Windows plugins on
Linux. Windows and macOS load their plugins natively. AU is not planned.

## Decisions

- **One IPC interface, one file per platform.**
  `libs/plugins/include/rgsdaw/plugins/Ipc.h` (`namespace ipc`) holds
  everything the DAW and host share. A `Stream` is a byte pipe with read
  timeouts. A `Connection` is a pair of streams, the DAW's end plus the
  child's. There is `SharedMemory`, a `Signal` (a wake/wait word for the
  audio handshake), and a `Process` (start, wait, kill, and how it ended).
  `Ipc_posix.cpp` serves Linux and macOS, `Ipc_win32.cpp` serves Windows.
  Handles cross the API as `ipc::Native` (an `intptr_t`), so the protocol
  code has no platform `#if`s.
- **Linux:** memfd shared memory and futex signals, as before (the RTSan
  exemption for the futex syscall lives in `Ipc_posix.cpp`). Child handles
  go to fds 3+ in `Spawn::inherit` order.
- **macOS:** POSIX shared memory (`shm_open`, unlinked as soon as it's
  mapped) in place of memfd. Signals are a socketpair, one byte per wake,
  read with `poll`. The plan said semaphores, but macOS doesn't implement
  unnamed POSIX semaphores, and named ones leave names behind after a crash.
  A socketpair gives the same blocking wait with a timeout and nothing to
  clean up. It's a syscall per wake, which is fine at block rate.
- **Windows:** anonymous pipes for the control stream. Anonymous pipes can't
  time out, so reads peek until data arrives or the deadline passes. Shared
  memory is a pagefile-backed file mapping, and signals are auto-reset
  events. `CreateProcessW` passes an explicit `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`,
  so the host inherits only its own handles, not every inheritable handle the
  DAW has open. Handle values keep their numbers in the child and go on the
  command line. The host has no console window (`CREATE_NO_WINDOW`).
- **Line protocol:** lines end in `\n`. The Windows host switches stdout to
  binary mode, so the C runtime doesn't add `\r`. The reader also drops a
  trailing `\r`, so a text-mode writer can't break the protocol.
- **Host (`apps/plughost`):** `Platform_posix.cpp` (dlopen) or
  `Platform_win32.cpp` (`LoadLibraryExW` with an altered search path, so a
  plugin's own DLLs load from beside it). `Platform_win32.cpp` is shared with
  the Wine bridge; the `__WINE__` parts are the `Z:\` path mapping and
  reporting crashes as SIGSEGV. Natively, a crash ends the host with the
  exception code, and the DAW reports e.g. "access violation". The event
  loop is `poll` on POSIX and `MsgWaitForMultipleObjects` on Windows. On
  Windows, plugin windows are top-level Win32 windows owned by the host.
- **Which host runs a plugin:** `NeedsBridge(plugin)` is true only for a
  Windows plugin on Linux. On macOS a Windows plugin is refused with a clear
  message.
- **Where plugins are looked for:**
  - Linux: `~/.clap`, `/usr/lib/clap`, `/usr/local/lib/clap`, and the
    same three for `vst3`. With the bridge, also the Common Files CLAP and
    VST3 folders inside the DAW's own Wine prefix.
  - Windows: `%COMMONPROGRAMFILES%\CLAP` and `\VST3`, and
    `%LOCALAPPDATA%\Programs\Common\CLAP` and `\VST3`.
  - macOS: `~/Library/Audio/Plug-Ins/{CLAP,VST3}` and
    `/Library/Audio/Plug-Ins/{CLAP,VST3}`.
  - `CLAP_PATH` and `VST3_PATH` are added on every platform, separated by
    `;` on Windows and `:` elsewhere.

## Testing

`plugin_tests` runs on every OS against test CLAP and VST3 plugins built for
that OS. The suite covers scanning, crash and hang isolation, latency, state,
notes, and offline rendering. On Windows it also opens each test synth's
editor, finds the real window on the desktop, checks its size, closes and
reopens it, and checks shutdown removes it. With `RGSDAW_SCREENSHOT_DIR` set,
it saves what the window shows; the Windows CI jobs upload those pictures.
Locally, the Windows build is checked with MinGW and run under Wine, which
runs the native host, not the bridge.
