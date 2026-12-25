#!/usr/bin/env python3
"""Where each channel's energy is: bands (dB relative to the total) for the part left alone (1-5 s) and the part
played (5.3-8 s), and the strongest tonal peaks left alone. tools/spectra.py [build/wav/chNN.wav ...]"""
import sys, wave
from pathlib import Path
import numpy as np
BANDS = [(20, 200), (200, 800), (800, 2500), (2500, 7000), (7000, 20000)]
def load(p):
    with wave.open(str(p)) as w:
        x = np.frombuffer(w.readframes(w.getnframes()), dtype="<i2").astype(np.float64).reshape(-1, 2) / 32768
    return x.mean(axis=1)
def bands(seg):
    S = np.abs(np.fft.rfft(seg * np.hanning(len(seg)))) ** 2
    f = np.fft.rfftfreq(len(seg), 1 / 44100)
    tot = S.sum()
    return [10 * np.log10(S[(f >= a) & (f < b)].sum() / tot + 1e-12) for a, b in BANDS], S, f
def peaks(S, f, k=5):
    sm = np.convolve(S, np.ones(41) / 41, mode="same")
    r = S / (sm + 1e-20)
    idx = [i for i in np.argsort(r)[::-1] if 30 < f[i] < 16000][:200]
    out = []
    for i in idx:
        if all(abs(f[i] - g) > 15 for g, _ in out):
            out.append((f[i], 10 * np.log10(r[i])))
        if len(out) == k:
            break
    return out
paths = sys.argv[1:] or sorted(str(p) for p in Path(__file__).resolve().parents[1].glob("build/wav/ch*.wav"))
print("bands (dB of total)   <200  200-800  0.8-2.5k  2.5-7k  >7k")
for p in paths:
    m = load(p)
    a, S, f = bands(m[44100:5 * 44100])
    b, _, _ = bands(m[int(5.3 * 44100):8 * 44100])
    pk = ", ".join(f"{fr:.0f}Hz(+{d:.0f})" for fr, d in peaks(S, f))
    print(f"{Path(p).name} idle  " + " ".join(f"{v:7.1f}" for v in a) + "   peaks " + pk)
    print(f"{'':8} play  " + " ".join(f"{v:7.1f}" for v in b))
