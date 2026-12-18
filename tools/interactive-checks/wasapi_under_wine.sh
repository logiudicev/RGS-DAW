#!/bin/bash
# Runs the Windows platform-audio test under Wine with WASAPI on an ALSA file sink,
# then reads the sink (float32 stereo 48 kHz) for the test's 1 kHz preview note.
cp /tmp/asoundrc-wine ~/.asoundrc && sed -i '/ctl.!default/d' ~/.asoundrc
rm -f /tmp/wine-wasapi-out.raw
WINEPREFIX=/tmp/wine-native WINEDEBUG=-all timeout 120 /usr/lib/wine/wine64 /home/claude/rgs-daw/build/win-cross/tests/rgsdaw_unit_tests.exe -tc="the platform audio*" -s 2>&1 | grep -E "MESSAGE|test cases"
rm -f ~/.asoundrc
python3 -c "
import numpy as np
a=np.fromfile('/tmp/wine-wasapi-out.raw',dtype=np.float32).reshape(-1,2)[:,0]
nz=np.flatnonzero(abs(a)>0.01); seg=a[nz[0]:nz[0]+4800]
print('tone Hz', len(np.flatnonzero((seg[:-1]<0)&(seg[1:]>=0)))*10, 'length', nz[-1]-nz[0], 'peak', round(float(abs(a).max()),3))"
