# Hardware testing

Some checks need real hardware and a person, so CI can't run them. They skip
themselves unless asked to run.

## MOTU M4: record a mic on input 1, play back centred

1. Plug in the M4, put a microphone on input 1, set its gain so talking
   shows on the M4's input light. Turn on 48 V if the mic needs it.
2. Make sure PipeWire is running (or JACK; or neither, for the ALSA path).
3. Build and run:

```
cmake --build --preset linux-debug
RGSDAW_HARDWARE_TESTS=1 ctest --preset linux-debug -L hardware --output-on-failure
```

   or run `build/linux-debug/tests/hardware_m4_record` directly to see its
   output as it goes.
4. When it says so, talk into the mic: 2 seconds of level readings, then
   3 seconds of recording. Then it plays the take back through the M4: you
   should hear yourself in the middle, equally in both ears or speakers.

It passes when: the M4 is found and its inputs are connected, input 1 shows
signal before recording, the take is about 3 seconds of mono audio with
signal and no dropped samples, and playback is identical on left and right.
The take is kept in your temp folder (the path is printed) so you can listen.

To test the ALSA fallback with the M4, stop PipeWire first
(`systemctl --user stop pipewire pipewire-pulse wireplumber`), run the check,
then start them again.

## In the app

1. Start `build/linux-debug/bin/rgs-daw`. The status bar shows the audio
   backend and the input device (Ctrl+Shift+I to choose the M4 if it isn't
   picked already).
2. Select a track, press Alt+1 (mono, input 1), A to arm: the input meter
   shows your level. I turns monitoring on and off.
3. Ctrl+R records, Space stops. A disarms; Space plays the take.
4. Shift+Left / Shift+Right pan, C centres.
