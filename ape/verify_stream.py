#!/usr/bin/env python3
"""Check a streamer.wasm run: chunked 440 Hz data, a full take, a clean cancel.

Streaming writes no WAV, so the app's own log is the only description of the
samples: one line per record_read chunk, carrying the app's peak and pitch
estimate. This checks that log — chunk sizes, the tone in every chunk that is
not the capture lead-in, the frame total, and the cancel handshake — so a
bridge that silently returns nothing, or bytes that are not the tone, fails.

Usage: verify_stream.py [path] [seconds] [frequency] [max_chunk_bytes]
Defaults: stream.log, 2 s, 440 Hz, 4096-byte reads.
"""
import re
import sys

path = sys.argv[1] if len(sys.argv) > 1 else "stream.log"
seconds = int(sys.argv[2]) if len(sys.argv) > 2 else 2
expected_hz = float(sys.argv[3]) if len(sys.argv) > 3 else 440.0
max_chunk = int(sys.argv[4]) if len(sys.argv) > 4 else 4096

lines = open(path, encoding="utf-8", errors="replace").read().splitlines()
chunks = []
for line in lines:
    m = re.match(
        r"\[app\] chunk (\d+): bytes=(\d+) frames=(\d+) peak=(\d+)% hz~(\d+)$", line)
    if m:
        chunks.append(tuple(int(group) for group in m.groups()))

# A failed import does not stop the app: WAMR links what it can and the run
# still returns, so "no chunk lines" is the shape a bad signature takes.
assert chunks, f"{path}: no chunk lines — did record_read resolve?"
assert len(chunks) >= 3, f"{path}: {len(chunks)} chunk(s); the take did not stream"

for index, size, frames, peak, hz in chunks:
    assert 0 < size <= max_chunk and size % 2 == 0, f"chunk {index}: size {size}"
    assert frames == size // 2, f"chunk {index}: {frames} frames for {size} bytes"
    assert peak <= 100, f"chunk {index}: peak {peak}%"

# The capture device can deliver a silent lead-in before the monitor source
# is up; every other chunk must carry the tone, and every loud chunk must be
# at the expected frequency (the app estimates pitch from zero crossings).
loud = [c for c in chunks if c[3] >= 40]
assert len(loud) >= max(2, len(chunks) - 2), (
    f"{path}: {len(chunks) - len(loud)} of {len(chunks)} chunks are silent")
off = [c for c in loud if abs(c[4] - expected_hz) > expected_hz * 0.1]
assert not off, f"{path}: chunks off {expected_hz:g} Hz: {[(c[0], c[4]) for c in off]}"

done = [line for line in lines if line.startswith("[app] stream done:")]
assert len(done) == 1, f"{path}: expected one completion line, got {done}"
m = re.match(
    r"\[app\] stream done: chunks=(\d+) frames=(\d+) seconds=(\d+\.\d\d)$", done[0])
assert m, f"{path}: unparsable completion line: {done[0]}"
completed, frames, reported = int(m.group(1)), int(m.group(2)), float(m.group(3))
assert completed == len(chunks), (
    f"{path}: completion counts {completed} chunks, log has {len(chunks)}")
assert frames == sum(c[2] for c in chunks), (
    f"{path}: completion frames {frames} != frames in the chunks")
assert frames == seconds * 16000, (
    f"{path}: {frames} frames, expected {seconds} s at 16 kHz")
assert abs(reported - seconds) <= 0.011, (
    f"{path}: completion reports {reported:g} s, expected {seconds} s")

assert any(line.startswith("[app] cancelling after chunks=") for line in lines), (
    f"{path}: the app never cancelled")
assert any(line.startswith("[app] cancelled rc=0") for line in lines), (
    f"{path}: cancel did not report success")
bad = [line for line in lines if "failed" in line]
assert not bad, f"{path}: the app reported a failure: {bad}"

print(f"{path}: chunks={len(chunks)} frames={frames} seconds={reported:.2f} "
      f"tone_chunks={len(loud)} cancel=ok")
print("stream OK")
