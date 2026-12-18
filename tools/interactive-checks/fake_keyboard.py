# A fake MIDI keyboard: a JACK client with a physical MIDI output port.
# Plays a list of (seconds, key, velocity, on) events after a start delay,
# then waits for the DAW to finish.
import jack, sys, time, threading
events = []
for a in sys.argv[2:]:
    t, k, v, on = a.split(":")
    events.append((float(t), int(k), int(v), on == "on"))
start_after = float(sys.argv[1])
client = jack.Client("FakeKeyboard", no_start_server=True)
port = client.midi_outports.register("midi_out", is_physical=True, is_terminal=True)
pending = []
lock = threading.Lock()
@client.set_process_callback
def process(frames):
    port.clear_buffer()
    with lock:
        for msg in pending:
            port.write_midi_event(0, msg)
        pending.clear()
with client:
    print("ready", flush=True)
    time.sleep(start_after)
    t0 = time.time()
    for t, k, v, on in events:
        while time.time() - t0 < t:
            time.sleep(0.001)
        with lock:
            pending.append(bytes([0x90 if on else 0x80, k, v]))
    time.sleep(1.0)
