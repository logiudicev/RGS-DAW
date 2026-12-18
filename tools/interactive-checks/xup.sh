#!/bin/bash
pgrep -f "Xvfb :99" >/dev/null || (Xvfb :99 -screen 0 1600x1000x24 >/dev/null 2>&1 &)
pgrep -f "Xvfb :98" >/dev/null || (Xvfb :98 -screen 0 2900x1700x24 >/dev/null 2>&1 &)
sleep 2
pgrep jackd >/dev/null || (jackd -d dummy -r 48000 -p 128 >/tmp/jack.log 2>&1 &)
sleep 1
