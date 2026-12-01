#!/usr/bin/env python3
"""Write a mono 16-bit WAV sine tone for the virtual-microphone test."""
import array
import math
import sys
import wave

path = sys.argv[1] if len(sys.argv) > 1 else "tone.wav"
seconds = float(sys.argv[2]) if len(sys.argv) > 2 else 30.0
rate = int(sys.argv[3]) if len(sys.argv) > 3 else 48000
frequency = float(sys.argv[4]) if len(sys.argv) > 4 else 440.0

count = int(rate * seconds)
samples = array.array(
    "h",
    (int(0.5 * 32767 * math.sin(2.0 * math.pi * frequency * i / rate))
     for i in range(count)),
)
if sys.byteorder == "big":
    samples.byteswap()

with wave.open(path, "wb") as w:
    w.setnchannels(1)
    w.setsampwidth(2)
    w.setframerate(rate)
    w.writeframes(samples.tobytes())

print(f"{path}: {seconds:g}s, {rate} Hz mono s16, {frequency:g} Hz")
