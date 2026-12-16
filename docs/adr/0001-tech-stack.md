# ADR 0001: Tech stack

- Status: Accepted
- Date: 2026-12-16

## Context

RGS-DAW is a standalone Linux-first DAW for Squashed Bug Games, linked to
Retro Game Studio through song folders. Performance and usability come first:
nothing that can block on the audio thread, near-zero CPU when idle, a smooth
GPU-drawn UI that is sharp on HiDPI screens, plugins out of process, keyboard
first, undo for everything. Starting budgets: an empty project opens in under
1 second, idle CPU stays under 1%.

## Decision

| Area | Choice |
| --- | --- |
| Language, build | C++20, CMake presets, Ninja; GCC and Clang on Linux, MSVC on Windows |
| Window, input, HiDPI | SDL3 |
| GPU drawing | SDL_GPU (Vulkan, Metal, D3D12); bgfx is the fallback |
| Shaders | HLSL compiled at build time with SDL_shadercross |
| Text | FreeType + HarfBuzz, glyph atlas at physical pixel size |
| UI | Our own retained widget tree with dirty-rect redraw; Dear ImGui for debug panels only |
| Audio out | JACK API first (pipewire-jack on Arch); WASAPI, CoreAudio later; ASIO only after a licence check |
| Plugin formats | CLAP first, VST3 in milestone 2 |
| Data files | nlohmann/json with a schema version in every file |
| Tests | doctest, matching Retro Game Studio |
| Real-time checks | Clang RealtimeSanitizer in a dedicated preset |
| Profiling | Tracy |
| Dependencies | CMake FetchContent pinned to exact tags; no manual installs |

## Consequences

- A fresh clone builds in one click in CLion on Linux, macOS and Windows.
- Retro Game Studio uses vcpkg; this repo does not. Shared code (libs/songfile)
  must use the host project's copy of a dependency when one exists (ADR 0002).
- An immediate-mode UI would redraw every frame, so writing our own retained UI
  is extra work we accept for the idle budget.
- Not used: JUCE (AGPLv3 or a paid licence, and it would own the whole app) and
  Qt (heavy, and not built for near-zero idle redraw).
