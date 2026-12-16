# Performance budgets

Every budget has a test that can fail. Budgets are checked on every CI run
(Linux, under Xvfb with software Vulkan) and should be re-checked on real
hardware before each milestone closes.

| Budget | Limit | Test | How it's measured |
| --- | --- | --- | --- |
| Empty project opens | under 1000 ms to first frame | `bench_startup_under_1s` | `rgsdaw-bench startup`: launches `rgs-daw --exit-after-first-frame` 10 times, worst run from process launch until the app prints `FIRST_FRAME` right after presenting |
| Idle CPU | under 1% | `bench_idle_under_1_percent` | `rgsdaw-bench idle`: launches `rgs-daw`, waits 3 s, then reads its user+system CPU time from `/proc/<pid>/stat` over 10 s |
| No allocation, locks or I/O on the audio thread | zero | `linux-rtsan` preset, all tests | RealtimeSanitizer aborts any `RGSDAW_NONBLOCKING` function that allocates, locks, sleeps or does file I/O; `rtsan_selfcheck_must_abort` proves it is live |

## Latest numbers

| Date | Machine | Build | Startup (worst of 10) | Idle CPU |
| --- | --- | --- | --- | --- |
| 2026-12-16 | Cloud VM, 2 cores, llvmpipe software Vulkan, Xvfb | Debug (GCC 13) | 185 ms | 0.00% |

## Why idle is near zero

- The event loop sleeps in `SDL_WaitEvent` whenever nothing is damaged.
- Frames are drawn only when something marked damage, and only the damaged
  area is redrawn into a persistent canvas.
- Presentation uses VSYNC, so even a busy UI never draws faster than the screen.
