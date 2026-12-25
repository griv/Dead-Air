#!/usr/bin/env python3
"""A spectrogram PNG per WAV (log frequency 30 Hz .. 20 kHz up, time across, dB as grey), with its waveform's
envelope underneath: tools/spectrogram.py OUT_DIR WAV ..."""
import sys, wave
from pathlib import Path
import numpy as np
from PIL import Image
def load(p):
    with wave.open(str(p)) as w:
        x = np.frombuffer(w.readframes(w.getnframes()), dtype="<i2").astype(np.float64).reshape(-1, 2) / 32768
    return x.mean(axis=1)
out = Path(sys.argv[1]); out.mkdir(parents=True, exist_ok=True)
for p in sys.argv[2:]:
    m = load(p)
    N, H, rows = 4096, 512, 240
    frames = (len(m) - N) // H
    win = np.hanning(N)
    f = np.fft.rfftfreq(N, 1 / 44100)
    edges = np.geomspace(30, 20000, rows + 1)
    img = np.zeros((rows, frames))
    for t in range(frames):
        S = np.abs(np.fft.rfft(m[t * H:t * H + N] * win)) ** 2
        c = np.cumsum(S)
        idx = np.searchsorted(f, edges)
        idx = np.clip(idx, 1, len(c) - 1)
        e = (c[idx[1:]] - c[idx[:-1]]) / np.maximum(idx[1:] - idx[:-1], 1)
        img[:, t] = 10 * np.log10(e + 1e-12)
    img = np.clip((img - img.max() + 80) / 80, 0, 1)[::-1]
    env = np.zeros((60, frames))
    for t in range(frames):
        a = np.abs(m[t * H:t * H + H]).max()
        h = int(min(a, 1) * 59)
        env[59 - h:, t] = 1
    im = Image.fromarray((np.vstack([img, np.zeros((4, frames)), env]) * 255).astype(np.uint8))
    im.save(out / (Path(p).stem + ".png"))
