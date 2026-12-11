# Voica

A tiny WebAssembly runtime with a microphone — the JVM pattern in
miniature, built to answer one question: *can you write a recorder once
and run it on every OS?*

Apps are portable `.wasm` files that run unchanged anywhere. The **host**
is the per-OS part: a WAMR interpreter plus a small native bridge —
`voica.record()` for files, and `record_start` / `record_read` /
`record_cancel` for streaming PCM — implemented on miniaudio (WASAPI on
Windows, CoreAudio on macOS, ALSA/PulseAudio on Linux). That bridge is
the piece WASI never standardized — which is why this runtime exists.

## Layout

- `host/` — the runtime (C, CMake). `main.c` embeds WAMR and registers
  the bridge; `bridge.c` is the miniaudio capture code (WAV files and
  streaming PCM chunks); `miniaudio.h` is vendored (0.11.22, public
  domain / MIT-0).
- `app/` — demo apps. `recorder.c` is freestanding C compiled to
  WebAssembly: it logs, records 3 seconds to `voica-out.wav`, logs done.
  `streamer.c` is the streaming counterpart: it pulls chunks with
  `record_read`, reports each chunk's level and rough pitch, then cancels
  a second take mid-stream.
- `ape/` — the one-file route (Actually Portable Executable):
  `launcher.c` extracts the matching host and chosen demo from the ZIP
  appended to the file, and runs the demo the first word names — or the
  `.wasm` path it is given; the build appends the binaries in `ape/payloads/` to
  the executable as a ZIP, and `gen_version.py` bakes in the version the
  host reports; `verify_wav.py` checks a recording's
  format and duration, `verify_stream.py` a streaming run's chunk log.
- `third_party/` — WAMR source, fetched by the build at a pinned tag
  (WAMR-2.4.6), not vendored.

## The app contract

Apps export `run()`. They may import from module `"voica"`:

| Import | Signature | Meaning |
| --- | --- | --- |
| `record` | `(path_ptr, path_len, seconds) -> i32` | Record to a 16 kHz mono 16-bit WAV at `path` (miniaudio converts the hardware's rate); 0 = success, non-zero = no usable take (2 = stopped short) |
| `record_start` | `(seconds) -> i32` | Start a 16 kHz mono 16-bit PCM stream; 0 = started, non-zero = no stream (no capture device, already active, or bad allocation) |
| `record_read` | `(buf_ptr, buf_len) -> i32` | Block until a chunk is ready, copy whole frames into `buf`; > 0 = bytes copied, 0 = take complete, -1 = failed or no active stream |
| `record_cancel` | `() -> i32` | Stop and discard the active stream; 0 = stopped (or nothing was active) |
| `log` | `(msg_ptr, msg_len)` | Print a message through the host |

`record` writes a WAV; the three stream imports give the app the same PCM
without a file. `record_read` is a blocking pull, not a callback: the
host's audio callback only fills a small ring, and the app's own code
runs between chunks, so it can inspect samples, react, or cancel while
capture continues. That also keeps every WAMR call on the app's thread.
Reads contain whole s16 frames; read until 0. A consumer that falls
behind overflows the ring and gets -1 instead of silently losing samples.
Only one recording (file or stream) can be active at a time. `--seconds`
applies to both forms; `--out` applies only to `record`.

A minimal stream loop:

```c
static unsigned char chunk[4096];
if (voica_record_start(3) == 0) {
    int n;
    while ((n = voica_record_read(chunk, sizeof chunk)) > 0) {
        /* chunk[0..n) is signed 16-bit mono PCM at 16 kHz. */
    }
}
```

Apps are freestanding: no libc, no WASI. Everything an app can do, it
does through the bridge — that's the whole design.

## Build & run

Prerequisites: cmake, a C compiler, and clang **with lld** (the app is
compiled with `clang --target=wasm32`; on Debian/Ubuntu that's the
`clang` and `lld` packages).

```sh
./build.sh            # Windows: build.bat
cd dist
./voica recorder.wasm
./voica streamer.wasm --seconds 2   # per-chunk stats, then a cancelled take
./voica --help                      # options and exit statuses, no app needed
./voica --version
./voica --device                    # list the capture devices this machine has
```

### Recording options

The app asks for 3 seconds to `voica-out.wav` by default, but the
person running the host can override that from the command line —
the overrides win over the app's request:

```sh
./voica recorder.wasm 10                    # record 10 seconds
./voica recorder.wasm --seconds 5 --out take5.wav
```

The host prints the take it resolved before the device opens —
`voica: recording 5 seconds to take5.wav`, or `voica: streaming 2
seconds` for the stream imports — so the default, or the override, is
visible up front instead of only in the file afterwards.

`--device` prints the capture devices this machine has, numbered from
`[0]` and marking the system default, then exits; recordings always use
that default. `--help` (`-h`) and `--version` (`-V`) answer without an
app. `--version` prints the release tag the binary was built from — the
tag the Release workflow is publishing, or `git describe` without the
leading `v` for a plain build — so a new release needs no code change to
report itself; a source tree with no git history says `unknown`. On Windows a path is UTF-8 end to end: the host reads the real
Unicode command line and widens paths for the file APIs instead of
handing UTF-8 to the ANSI-codepage `fopen()`, so a non-ASCII `--out` name
works. Ctrl-C ends a take cleanly — capture stops, the WAV header is
patched, and the host prints how much it kept and exits 1: the file
plays, but the take is unfinished. A denied microphone permission (macOS
TCC, Windows privacy settings) is reported as exactly that, with where to
grant it, instead of the misleading "no capture device available".

A take length must be a whole number of seconds from 1 to 3600.
Anything else — `0`, `-5`, `10x`, a flag with no value, or `--out`
with no path — is rejected with a message and exit status 2 rather
than reinterpreted.

The same options work on the one-file APE build (`voica-all.com`,
see the APE test workflow), which passes its arguments through to
the host it extracts; `stream` as the first word runs the streaming
demo instead of the recorder, and a `.wasm` path runs your own app
instead of either.

A take that ends before its frame budget is a failure, not a short
success: the WAV stays valid (just shorter), the bridge logs the
shortfall, the app logs `record failed`, and `voica` exits non-zero.
The WAV header is written from the rate the frames are actually
delivered at, so a file never claims a tempo its samples do not have.

## Release files

A GitHub Release is published by the **Release** workflow
(`.github/workflows/release.yml`) when a `v*` tag is pushed, or from the
Actions tab, which asks for the tag to create. It ships six files, all
produced by the one build definition in `build.yml`, which starts every
host before uploading it — so each binary you download is one the
pipeline built and ran:

| File | What it is | Use it when |
| --- | --- | --- |
| `voica-linux-x64` | Linux x64 host, stripped. Built on Ubuntu 22.04, so its glibc floor is older than the newest runners'. | You run `.wasm` apps on Linux. |
| `voica-win32-x64.exe` | Windows x64 host. | You run `.wasm` apps on Windows. |
| `voica-darwin-universal` | macOS host for Apple silicon and Intel (arm64 and x64 lipo-merged). | You run `.wasm` apps on macOS. |
| `recorder.wasm` | The demo from `app/recorder.c`: records 3 seconds to `voica-out.wav`. | You want to check a host end to end, or a starting point for your own app. |
| `streamer.wasm` | The streaming demo: per-chunk level and pitch, then a cancelled take. | You want to watch the `record_read` loop run. |
| `voica-all.com` | The APE: the three hosts, both demos, and any `.wasm` you point it at, in one file. | You want a portable runtime, or to record or stream with nothing to install. |

The hosts are the same runtime, so one `.wasm` runs on all of them. Take
the host for the machine and give it your app:

```sh
./voica-linux-x64 recorder.wasm 5          # Linux
voica-win32-x64.exe recorder.wasm 5        # Windows
./voica-darwin-universal recorder.wasm 5   # macOS
```

`voica-all.com` is the shortcut for "just let me record": it carries the
demo apps, and its arguments are recording options unless the first one
is a `.wasm` path. The first word picks what runs — `stream` selects the
streaming demo, `record` is accepted but optional, so `voica-all.com 5`
records as it always has, and a `.wasm` path runs your own app. A host
run — recording, streaming, `--device`, or your own app — extracts the
host, and the chosen demo when there is one, to `~/.voica-all`, overwriting
whatever was there, so a newer download is never stale:

```sh
chmod +x voica-all.com                    # once, on macOS and Linux
./voica-all.com 5 --out take5.wav         # record 5 seconds
./voica-all.com stream --seconds 2        # per-chunk stats, then a cancel
./voica-all.com my-app.wasm 5             # your app, on the portable host
```

Every file answers `--version` with the tag it was built from, which is
how two downloads are told apart; `--help` lists the options and exit
statuses without an app, and on `voica-all.com` the demo modes and the
app-path form too:

```sh
./voica-linux-x64 --version   # e.g. voica 0.0.4
./voica-all.com --version
```

`voica-all.com` answers `--help` and `--version` itself; the version is a
string packed into the file. Neither needs an extraction, so both work
with a read-only `HOME` or a full disk.

APE stands for Actually Portable Executable: a Cosmopolitan format that
packs native code for several operating systems into one file. The APE
test workflow runs the `voica-all.com` from this same build definition
on all three systems, so the one-file route is exercised on every
change. A macOS binary downloaded in a browser carries the quarantine
flag; if Gatekeeper refuses it, `xattr -d com.apple.quarantine <file>`
clears that.

On Windows, `voica-all.com` hands back the host's exit status through
Cosmopolitan's encoding — a usage error arrives as 33280 in PowerShell,
not 2 — and Git Bash shows 0 for it, so read stderr for the reason
instead of checking `$?`.

## Measured sizes (Linux x64, v0.0.4)

- Host: **561,928 bytes** stripped (~640 KB unstripped)
- Demo app (`recorder.wasm`): **616 bytes**
- Streaming demo (`streamer.wasm`): **5,427 bytes**
- The same `recorder.wasm` runs on every host build — that's the point.

## Honest notes

- The per-OS part did not disappear; it moved into the host, where it
  is paid once per platform instead of once per app. One portable app,
  three small hosts.
- The sandbox this was first built in has no microphone. Its first
  end-to-end proof recorded 3.00 s of valid silence because miniaudio
  fell back to its null device; that fallback is now compiled out, so a
  machine with no capture device fails loudly and writes no WAV. The APE
  test exercises the positive path on Linux with a PulseAudio null sink
  and a 440 Hz tone, and checks the WAV is non-silent at that frequency. It
  also streams that tone through `streamer.wasm`, requiring chunked 440 Hz
  data, a completed take and a clean cancel.
  Hosted Windows and macOS runners are expected to have no capture
  device, so their legs expect that failure; a real device takes the
  success path, and a short take may still leave a shorter WAV. First run
  on a real microphone is still the real-mic calibration.
- WAMR is configured interpreter-only (no AOT/JIT, no libc/WASI) — the
  smallest honest configuration for this job.
