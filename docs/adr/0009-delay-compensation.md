# ADR 0009: Plugin delay compensation and plugin tails

Status: accepted (December 2026)

## Context

Some processors are late: the Limiter looks ahead 1.5 ms, a sandboxed
plugin is one block late (its audio travels to the host process and back,
ADR 0003), and plugins can add latency of their own (lookahead, linear-phase
filters). Without compensation a channel with such a plugin plays behind the
others, sends smear against their direct paths, and exported stems start late
against their section, which the game engine cannot fix.

Two related gaps: the DAW guessed every plugin's tail at 4 s, and a block
split in two (at a loop point, or at a section's end in export) made a
sandboxed plugin output silence for that block, because its "one block late"
was counted in calls rather than frames.

## Decisions

- **Every processor reports its latency** (`LatencyAt(blockFrames)` on
  inserts and instruments). Built-in effects report theirs whether or not
  they are bypassed: the dry signal is delayed to match, so a bypass never
  shifts timing.
- **Delays where paths meet.** `RenderGraph::Prepare` works out each
  channel's chain latency and each bus's, and gives every edge into a bus or
  into Master (channel output, send, bus output) a delay that lines it up
  with the latest input there. Delay lines carry their audio across graph
  swaps when their length is unchanged. A channel keeps running on silence
  until what is in its delays has come out, so nothing stale plays later.
- **A sandboxed plugin is late by a fixed number of frames**, the device's
  block size, through a small output queue: calls of any size up to that
  stay exactly in time. Export sets its plugins to its own block size and to
  an offline mode in which each call waits for the host instead of playing
  silence when it runs behind.
- **Plugins report latency and tail** (CLAP latency and tail extensions;
  VST3 `getLatencySamples` and `getTailSamples`) on load and whenever they
  change (the host polls every 100 ms). A change rebuilds the graph. A VST3
  tail of 0 is treated as unknown, since the SDK default says "no tail" for
  plugins that never set it; unknown keeps the 4 s guess.
- **Export removes the whole mix's latency** from the front of each stem,
  so stems start exactly at their section.

## Consequences

- The live mix is as late as its slowest path. Monitoring a live input
  through a channel hears that latency too; a low-latency monitoring mode
  can come later if it is missed.
- The transport and meters are not shifted; only alignment between paths is
  compensated live.
