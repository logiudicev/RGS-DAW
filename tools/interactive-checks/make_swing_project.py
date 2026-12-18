import json, os, sys
root = sys.argv[1]; os.makedirs(root, exist_ok=True)
p = {"schemaVersion": 14, "name": "Swing Test", "nextTrackId": 2,
     "tracks": [{"id": 1, "name": "Hat", "source": "tone", "toneHz": 1000.0, "gainDb": 0.0, "pan": 0.0, "muted": False, "color": 2, "output": 0}],
     "tempo": 120.0, "masterGainDb": 0.0, "timeSignature": {"beatsPerBar": 4, "beatUnit": 4},
     "nextPatternId": 2, "patterns": [{"id": 1, "name": "Hats", "color": 2, "lengthSteps": 16, "channels": [{"track": 1, "steps": "x" * 16, "notes": []}]}],
     "nextClipId": 2, "clips": [{"id": 1, "lane": 0, "startBeat": 0.0, "lengthBeats": 16.0, "kind": "pattern", "pattern": 1}],
     "nextBusId": 1, "buses": [], "nextInsertId": 1, "nextSectionId": 1, "sections": []}
json.dump(p, open(os.path.join(root, "project.json"), "w"), indent=2)
