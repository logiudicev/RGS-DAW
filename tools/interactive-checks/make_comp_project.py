import json, math, struct, wave, os, sys
root = sys.argv[1]
os.makedirs(os.path.join(root, "takes"), exist_ok=True)
rate = 48000
def tone(path, hz, seconds):
    n = int(rate * seconds)
    with wave.open(path, "wb") as w:
        w.setnchannels(1); w.setsampwidth(2); w.setframerate(rate)
        frames = bytearray()
        for i in range(n):
            # a sung-phrase-like envelope: notes with gaps every beat (0.5 s at 120 BPM)
            beat_pos = (i / rate) % 0.5
            env = 1.0 if beat_pos < 0.4 else 0.15
            v = int(0.3 * env * math.sin(2 * math.pi * hz * i / rate) * 32767)
            frames += struct.pack("<h", v)
        w.writeframes(bytes(frames))
names = ["Vocal-20261217-100000.wav", "Vocal-20261217-100100.wav", "Vocal-20261217-100200.wav"]
for name, hz in zip(names, [220, 330, 440]):
    tone(os.path.join(root, "takes", name), hz, 5.0)
clips = []
for i, name in enumerate(names):
    clips.append({"id": i + 1, "lane": i, "startBeat": 4.0, "lengthBeats": 8.0, "kind": "audio", "track": 1,
                  "take": "takes/" + name, **({"muted": True} if i < 2 else {})})
project = {
    "schemaVersion": 9, "name": "Comp Test", "nextTrackId": 2,
    "tracks": [{"id": 1, "name": "Vocal", "source": "input", "gainDb": 0.0, "pan": 0.0, "muted": False, "color": 3,
                "take": "takes/" + names[2], "output": 1}],
    "nextBusId": 2, "buses": [{"id": 1, "name": "Vocals", "color": 3, "gainDb": 0.0, "pan": 0.0, "muted": False, "stem": "vocals"}],
    "nextSectionId": 2, "sections": [{"id": 1, "name": "Verse", "kind": "verse", "startBeat": 4.0, "endBeat": 12.0}],
    "tempo": 120.0, "masterGainDb": 0.0, "timeSignature": {"beatsPerBar": 4, "beatUnit": 4},
    "nextPatternId": 2, "patterns": [{"id": 1, "name": "Pattern 1", "color": 0, "lengthSteps": 16, "channels": []}],
    "nextClipId": 4, "clips": clips,
}
json.dump(project, open(os.path.join(root, "project.json"), "w"), indent=2)
print("ok")
