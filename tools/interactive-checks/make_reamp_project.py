import json, os, struct, sys
import numpy as np, soundfile as sf
root, clap = sys.argv[1], sys.argv[2]
os.makedirs(os.path.join(root, "takes"), exist_ok=True)
os.makedirs(os.path.join(root, "plugin-states"), exist_ok=True)
sr = 48000
t = np.arange(int(2.0 * sr)) / sr
di = (0.5 * np.sin(2 * np.pi * 220 * t)).astype(np.float32)  # 2 s DI, a held A3
sf.write(os.path.join(root, "takes", "Guitar-DI.wav"), di, sr, subtype="FLOAT")
with open(os.path.join(root, "plugin-states", "insert-1.state"), "wb") as f:
    f.write(b"rgsdaw-plugin-state 1\ncom.squashedbuggames.test.gain\nRGST" + struct.pack("<f", 0.25))
project = {
    "schemaVersion": 11, "name": "Reamp Test", "nextTrackId": 2,
    "tracks": [{"id": 1, "name": "Guitar DI", "source": "input", "gainDb": -3.0, "pan": 0.0, "muted": False, "color": 1,
                "take": "takes/Guitar-DI.wav", "output": 0,
                "inserts": [{"id": 1, "plugin": {"path": clap, "id": "com.squashedbuggames.test.gain", "name": "RGS Test Gain"}},
                            {"id": 2, "effect": "delay"}]}],
    "tempo": 120.0, "masterGainDb": 0.0, "timeSignature": {"beatsPerBar": 4, "beatUnit": 4},
    "nextPatternId": 2, "patterns": [{"id": 1, "name": "Pattern 1", "color": 0, "lengthSteps": 16, "channels": []}],
    "nextClipId": 2, "clips": [{"id": 1, "lane": 0, "startBeat": 4.0, "lengthBeats": 4.0, "kind": "audio", "track": 1, "take": "takes/Guitar-DI.wav"}],
    "nextBusId": 1, "buses": [], "nextInsertId": 3, "nextSectionId": 1, "sections": [],
}
json.dump(project, open(os.path.join(root, "project.json"), "w"), indent=2)
print("ok")
