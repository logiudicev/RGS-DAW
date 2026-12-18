import json, os, sys
root = sys.argv[1]; os.makedirs(root, exist_ok=True)
notes = [{"key": 60, "start": 0.3, "length": 1.6, "velocity": 0.8},
         {"key": 64, "start": 2.2, "length": 0.9, "velocity": 0.8},
         {"key": 67, "start": 3.85, "length": 1.1, "velocity": 0.8},
         {"key": 72, "start": 6.4, "length": 1.7, "velocity": 0.8},
         {"key": 67, "start": 9.1, "length": 0.8, "velocity": 0.8},
         {"key": 64, "start": 11.7, "length": 2.2, "velocity": 0.8}]
p = {"schemaVersion": 12, "name": "Quantize Test", "nextTrackId": 2,
     "tracks": [{"id": 1, "name": "Keys", "source": "tone", "gainDb": 0.0, "pan": 0.0, "muted": False, "color": 3, "output": 0}],
     "tempo": 120.0, "masterGainDb": 0.0, "timeSignature": {"beatsPerBar": 4, "beatUnit": 4},
     "nextPatternId": 2, "patterns": [{"id": 1, "name": "Loose", "color": 3, "lengthSteps": 16, "channels": [{"track": 1, "steps": "." * 16, "notes": notes}]}],
     "nextClipId": 1, "clips": [], "nextBusId": 1, "buses": [], "nextInsertId": 1, "nextSectionId": 1, "sections": []}
json.dump(p, open(os.path.join(root, "project.json"), "w"), indent=2)
