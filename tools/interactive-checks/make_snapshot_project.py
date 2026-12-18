import json, os, struct, sys
root, clap = sys.argv[1], sys.argv[2]
os.makedirs(os.path.join(root, "plugin-states"), exist_ok=True)
def state(path, gain):
    with open(path, "wb") as f:
        f.write(b"rgsdaw-plugin-state 1\n" + b"com.squashedbuggames.test.gain\n" + b"RGST" + struct.pack("<f", gain))
state(os.path.join(root, "plugin-states", "insert-1.state"), 1.0)
state(os.path.join(root, "plugin-states", "section-2-insert-1.state"), 0.25)
notes = [{"key": 57, "start": 0.0, "length": 64.0, "velocity": 1.0}]  # A3 held across both sections
project = {
    "schemaVersion": 11, "name": "Snapshot Test", "nextTrackId": 2,
    "tracks": [{"id": 1, "name": "Lead", "source": "tone", "gainDb": 0.0, "pan": 0.0, "muted": False, "color": 2,
                "instrument": {"path": clap, "id": "com.squashedbuggames.test.synth", "name": "RGS Test Synth"},
                "inserts": [{"id": 1, "plugin": {"path": clap, "id": "com.squashedbuggames.test.gain", "name": "RGS Test Gain"}}],
                "output": 1}],
    "tempo": 120.0, "masterGainDb": 0.0, "timeSignature": {"beatsPerBar": 4, "beatUnit": 4},
    "nextPatternId": 2,
    "patterns": [{"id": 1, "name": "Hold", "color": 2, "lengthSteps": 64, "channels": [{"track": 1, "steps": "." * 64, "notes": notes}]}],
    "nextClipId": 2, "clips": [{"id": 1, "lane": 0, "startBeat": 0.0, "lengthBeats": 16.0, "kind": "pattern", "pattern": 1}],
    "nextBusId": 2, "buses": [{"id": 1, "name": "Leads", "color": 2, "gainDb": 0.0, "pan": 0.0, "muted": False, "stem": "leads"}],
    "nextInsertId": 2,
    "nextSectionId": 3,
    "sections": [{"id": 1, "name": "Verse", "kind": "verse", "startBeat": 0.0, "endBeat": 8.0},
                 {"id": 2, "name": "Breakdown", "kind": "breakdown", "startBeat": 8.0, "endBeat": 16.0, "snapshots": [{"insert": 1}]}],
}
json.dump(project, open(os.path.join(root, "project.json"), "w"), indent=2)
print("ok")
