import json, os, sys
root = sys.argv[1]; clap = sys.argv[2]
os.makedirs(root, exist_ok=True)
# A beat over 2 bars (32 steps): kick, snare, hats, toms, ride, crash-ish OH, room
hits = []
for s in range(0, 32, 4): hits.append((36, s))          # kick on beats
for s in (4, 12, 20, 28): hits.append((38, s))           # snare on 2 and 4
for s in range(0, 32, 2): hits.append((42, s))           # hats 8ths
hits += [(48, 24), (45, 26), (51, 16), (49, 0), (47, 8)] # toms, ride, OH, room
notes = [{"key": k, "start": float(s), "length": 1.0, "velocity": 0.9} for k, s in hits]
project = {
    "schemaVersion": 10, "name": "Kit Test", "nextTrackId": 2,
    "tracks": [{"id": 1, "name": "Drums", "source": "tone", "gainDb": 0.0, "pan": 0.0, "muted": False, "color": 1,
                "instrument": {"path": clap, "id": "com.squashedbuggames.test.drumkit", "name": "RGS Test Drum Kit"}}],
    "tempo": 120.0, "masterGainDb": 0.0, "timeSignature": {"beatsPerBar": 4, "beatUnit": 4},
    "nextPatternId": 2,
    "patterns": [{"id": 1, "name": "Beat", "color": 1, "lengthSteps": 32, "channels": [{"track": 1, "steps": "." * 32, "notes": notes}]}],
    "nextClipId": 3,
    "clips": [{"id": 1, "lane": 0, "startBeat": 0.0, "lengthBeats": 8.0, "kind": "pattern", "pattern": 1},
              {"id": 2, "lane": 0, "startBeat": 8.0, "lengthBeats": 8.0, "kind": "pattern", "pattern": 1}],
}
json.dump(project, open(os.path.join(root, "project.json"), "w"), indent=2)
print("ok")
