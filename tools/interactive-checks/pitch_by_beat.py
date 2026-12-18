import sys, numpy as np, soundfile as sf
data, rate = sf.read(sys.argv[1], always_2d=True)
mono = data.mean(axis=1)
section_start_beat = float(sys.argv[2]); tempo = 120.0
spb = 60.0 / tempo
print(f"{len(mono)/rate:.2f} s at {rate} Hz")
for i in range(int(len(mono) / rate / (spb / 2))):
    a = int(i * spb / 2 * rate); b = int(a + 0.3 * spb * rate)  # the sounding part of each half beat
    seg = mono[a:b]
    if len(seg) < 512: break
    spec = np.abs(np.fft.rfft(seg * np.hanning(len(seg))))
    f = np.fft.rfftfreq(len(seg), 1 / rate)[np.argmax(spec)]
    level = 20 * np.log10(max(np.sqrt(np.mean(seg ** 2)), 1e-9))
    print(f"beat {section_start_beat + i * 0.5:5.1f}: {f:6.1f} Hz  {level:6.1f} dBFS")
