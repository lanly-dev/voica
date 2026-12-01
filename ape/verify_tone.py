#!/usr/bin/env python3
"""Check a recorded WAV is non-silent and carries the expected tone.

Usage: verify_tone.py [path] [frequency] [min_rms]
Defaults: voica-out.wav, 440 Hz, 0.02 RMS (full scale = 1.0).
"""
import math
import struct
import sys
import wave

path = sys.argv[1] if len(sys.argv) > 1 else "voica-out.wav"
expected = float(sys.argv[2]) if len(sys.argv) > 2 else 440.0
min_rms = float(sys.argv[3]) if len(sys.argv) > 3 else 0.02

w = wave.open(path)
channels, rate, width = w.getnchannels(), w.getframerate(), w.getsampwidth()
assert channels == 1, "expected mono"
assert width == 2, "expected 16-bit"

raw = w.readframes(w.getnframes())
count = len(raw) // 2
assert count > 0, "WAV has no frames"
samples = struct.unpack("<%dh" % count, raw)

rms = math.sqrt(sum(sample * sample for sample in samples) / count) / 32768.0

# Goertzel at the expected frequency: a pure tone of amplitude A gives
# |X| = A * N / 2, so the recovered amplitude is 2 * sqrt(power) / N.
coeff = 2.0 * math.cos(2.0 * math.pi * expected / rate)
s1 = s2 = 0.0
for sample in samples:
    s0 = sample + coeff * s1 - s2
    s2, s1 = s1, s0
power = s1 * s1 + s2 * s2 - coeff * s1 * s2
tone_amplitude = 2.0 * math.sqrt(max(power, 0.0)) / count / 32768.0

print(f"{path}: rate={rate} seconds={count / rate:.2f} "
      f"rms={rms:.3f} tone={tone_amplitude:.3f} at {expected:g} Hz")
assert rms >= min_rms, f"WAV is silent (rms {rms:.3f} < {min_rms})"
assert tone_amplitude >= 0.1, (
    f"expected a {expected:g} Hz tone (amplitude {tone_amplitude:.3f})")
print("tone OK")
