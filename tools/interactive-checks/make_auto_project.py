import json, os, sys
root = sys.argv[1]; os.makedirs(root, exist_ok=True)
p = {"schemaVersion": 13, "name": "Automation Test", "nextTrackId": 3,
     "tracks": [{"id": 1, "name": "Pad", "source": "tone", "gainDb": 0.0, "pan": 0.0, "muted": False, "color": 1, "output": 0,
                 "inserts": [{"id": 1, "effect": "eq", "params": {}, "bypass": False}]},
                {"id": 2, "name": "Bass", "source": "tone", "gainDb": -6.0, "pan": 0.0, "muted": False, "color": 4, "output": 0}],
     "tempo": 120.0, "masterGainDb": 0.0, "timeSignature": {"beatsPerBar": 4, "beatUnit": 4},
     "nextPatternId": 2, "patterns": [{"id": 1, "name": "Held", "color": 1, "lengthSteps": 64,
        "channels": [{"track": 1, "steps": "." * 64, "notes": [{"key": 69, "start": 0.0, "length": 64.0, "velocity": 0.8}]},
                     {"track": 2, "steps": "." * 64, "notes": [{"key": 45, "start": 0.0, "length": 64.0, "velocity": 0.8}]}]}],
     "nextClipId": 2, "clips": [{"id": 1, "lane": 0, "startBeat": 0.0, "lengthBeats": 16.0, "kind": "pattern", "pattern": 1}],
     "nextBusId": 1, "buses": [], "nextInsertId": 2, "nextSectionId": 1, "sections": []}
json.dump(p, open(os.path.join(root, "project.json"), "w"), indent=2)
