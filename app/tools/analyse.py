#!/usr/bin/env python3
"""Check the host simulator's WAVs (tools/render.sh): clipping, DC offset, silence, runaway feedback, and a sketch
of each file's sound (level, brightness, how much it moves).

  tools/analyse.py [build/wav/*.wav]

Per file: peak and RMS (dBFS), clipped samples (|x| >= 32700 of 32767), DC (the mean, % of full scale), the quietest
and loudest 0.5 s windows, the spectral centroid, and two flags:
  SILENT   a 0.5 s window below -65 dBFS while the power is on (the first 0.3 s, a fade-in, is skipped)
  RUNAWAY  the last 3 s louder than the 3 s before by more than 6 dB while nothing new is played, or more than half
           the windows within 1 dB of the limiter's ceiling
Exits 1 when any file clips, has DC over 0.5 %, or is flagged."""
import sys
import wave
from pathlib import Path

import numpy as np

CEIL = 20 * np.log10(0.97)


def load(p):
    with wave.open(str(p)) as w:
        n, ch = w.getnframes(), w.getnchannels()
        x = np.frombuffer(w.readframes(n), dtype="<i2").astype(np.float64).reshape(-1, ch)
    return x / 32768.0


def db(v):
    return 20 * np.log10(max(v, 1e-9))


def windows(x, sec=0.5):
    n = int(44100 * sec)
    k = len(x) // n
    return np.array([np.sqrt(np.mean(x[i * n:(i + 1) * n] ** 2)) for i in range(k)])


def centroid(m):
    seg = m[: 44100 * 8] if len(m) > 44100 * 8 else m
    spec = np.abs(np.fft.rfft(seg * np.hanning(len(seg))))
    f = np.fft.rfftfreq(len(seg), 1 / 44100)
    return float(np.sum(f * spec) / max(np.sum(spec), 1e-12))


def main(paths):
    bad = 0
    print(f"{'file':12} {'peak':>6} {'rms':>6} {'clip':>5} {'dc%':>6} {'min':>6} {'max':>6} {'cent':>6}  flags")
    for p in paths:
        x = load(p)
        m = x.mean(axis=1)
        peak = db(np.abs(x).max())
        rms = db(np.sqrt(np.mean(x ** 2)))
        clip = int(np.sum(np.abs(x) >= 32700 / 32768))
        dc = float(np.max(np.abs(x.mean(axis=0)))) * 100
        w = windows(m)
        wdb = np.array([db(v) for v in w])
        live = wdb[1:]
        flags = []
        name = Path(p).name
        # (holds.wav has the power off; emNN.wav are the emitters alone, nothing else: PACKET's gaps are silence)
        if name != "holds.wav" and not name.startswith("em") and len(live) and live.min() < -65:
            flags.append("SILENT")
        if len(wdb) >= 12 and np.mean(w[-6:] ** 2) > 4 * np.mean(w[-12:-6] ** 2) and wdb[-6:].mean() > -30:
            flags.append("RUNAWAY")
        if len(wdb) and np.mean(wdb > CEIL - 4) > 0.5:
            flags.append("RUNAWAY(at the ceiling)")
        if clip or dc > 0.5 or flags:
            bad += 1
        print(f"{name:12} {peak:6.1f} {rms:6.1f} {clip:5d} {dc:6.3f} {live.min() if len(live) else 0:6.1f} "
              f"{wdb.max() if len(wdb) else 0:6.1f} {centroid(m):6.0f}  {' '.join(flags)}")
    return 1 if bad else 0


if __name__ == "__main__":
    args = sys.argv[1:] or sorted(str(p) for p in Path(__file__).resolve().parents[1].glob("build/wav/*.wav"))
    sys.exit(main(args))
