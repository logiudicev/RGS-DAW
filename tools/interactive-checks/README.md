# Interactive-check helpers

Scripts used in the Claude sandbox to check features by hand (December 2026).
They aren't part of the build or CI, and they assume that sandbox's layout
(/tmp paths, Xvfb on :99, a dummy jackd, the projects folder /tmp/n/proj).
Kept so the checks can be repeated; adjust the paths before using them elsewhere.

- `xup.sh`: starts Xvfb (:99, :98) and jackd on its dummy driver (128 frames).
- `run2.sh` / `run3.sh`: start the debug / release DAW on a display with a
  settings folder (env: DISP W H ZOOM CFG, optional EXTRA, SKIN).
- `make_*_project.py <folder>`: write a test song (automation, swing, kit,
  quantize, reamp, snapshot, comping).
- `fake_keyboard.py <start_after> t:key:vel:on|off ...`: a JACK MIDI keyboard.
- `pitch_by_beat.py`: pitch of a recording, beat by beat.
- `wasapi_under_wine.sh` + `asoundrc-wine`: runs the Windows platform-audio
  test under Wine with WASAPI on an ALSA file sink and checks the 1 kHz note.
