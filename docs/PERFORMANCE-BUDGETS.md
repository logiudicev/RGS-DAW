# Performance budgets

Every budget has a test that can fail. Budgets are checked on every CI run
(Linux, under Xvfb with software Vulkan) and should be re-checked on real
hardware before each milestone closes.

| Budget | Limit | Test | How it's measured |
| --- | --- | --- | --- |
| Empty project opens | under 1000 ms to first frame | `bench_startup_under_1s` | `rgsdaw-bench startup`: launches `rgs-daw --exit-after-first-frame` 10 times, worst run from process launch until the app prints `FIRST_FRAME` right after presenting |
| Idle CPU, no audio | under 1% | `bench_idle_under_1_percent_no_audio` | `rgsdaw-bench idle ... --no-audio`: launches `rgs-daw`, waits 3 s, then reads its user+system CPU time from `/proc/<pid>/stat` over 10 s |
| Idle CPU, JACK running | under 1% | `bench_idle_under_1_percent_with_audio` | Same, over 20 s, with the app connected to JACK; includes the audio thread, which keeps running while stopped |
| No allocation, locks or I/O on the audio thread | zero | `linux-rtsan` preset, all tests | RealtimeSanitizer aborts any `RGSDAW_NONBLOCKING` function that allocates, locks, sleeps or does file I/O; `rtsan_selfcheck_must_abort` proves it is live |

## Latest numbers

| Date | Machine | Build | Startup (worst of 10) | Idle, no audio | Idle, JACK 48 kHz / 128 |
| --- | --- | --- | --- | --- | --- |
| 2026-12-16 | Cloud VM, 2 cores, llvmpipe software Vulkan, Xvfb, jackd dummy driver | Debug (GCC 13) | 185 ms | 0.00% | 0.65% (all in the JACK callback thread) |

## Why idle is near zero

- The event loop sleeps in `SDL_WaitEvent` whenever nothing is damaged.
- Frames are drawn only when something marked damage, and only the damaged
  area is redrawn into a persistent canvas.
- Presentation uses VSYNC, so even a busy UI never draws faster than the screen.

## Audio while stopped

The JACK client stays active while the transport is stopped, so routing made
in other JACK tools is kept and playback starts instantly. Its callback runs
every block (375 times a second at 128 frames) and writes silence; on the
cloud VM that costs 0.65% of a core. If this proves too high on real hardware,
the option is to deactivate the client after a few idle seconds.

## RealtimeSanitizer exemptions

One, on purpose: `FutexWake` (libs/plugins/src/Protocol.cpp), the `FUTEX_WAKE`
syscall the audio thread uses to tell a plugin host process that a block is
ready. RTSan flags every raw `syscall()`, but `FUTEX_WAKE` never blocks; it
wakes the sleeper and returns, without allocating, locking or touching files.
Any new exemption needs the same written justification here.
