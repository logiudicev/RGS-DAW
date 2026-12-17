# ADR 0004: Licences of what we build on

- Status: Accepted
- Date: 2026-12-16

## Context

The DAW may one day ship to other people. The licence of every dependency
decides what we must publish when we do, so each is recorded before use.
This is a working record, not legal advice; check again before any release.

## Decision

| Component | Licence | What it means for us |
| --- | --- | --- |
| CLAP headers (1.2.11) | MIT | Free to use; keep the notice |
| VST3 SDK (3.8.1; base, pluginterfaces, public.sdk) | MIT | Free to use; keep the notice |
| SDL3 (3.4.22) | zlib | Free to use |
| nlohmann/json | MIT | Free to use; keep the notice |
| doctest | MIT | Tests only |
| FreeType (2.14.3) | FTL or GPLv2 (we take FTL) | Credit FreeType in the docs |
| HarfBuzz (15.2.0) | MIT ("Old MIT") | Free to use; keep the notice |
| Tracy | BSD-3-Clause | Free to use; keep the notice (not added yet) |
| Inter font (assets/fonts) | SIL Open Font License 1.1 | Bundled with its licence file; may not be sold on its own |
| Wine (bundled later) | LGPL-2.1 or later | If shipped: provide Wine's source and our patches |
| yabridge | GPL-3.0 | Not used. Its code is never copied into this repo |
| ASIO SDK | GPLv3 or proprietary | Not used until its licence is checked |
| VST2 | Not covered by the VST3 licence | Not used |
| JUCE | AGPLv3 or paid | Not used |

## Consequences

- Every new dependency gets a row here in the same change that adds it.
- Third-party notices are collected into one file before any release.
