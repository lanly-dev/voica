# AGENTS.md — Voica

Tiny WebAssembly runtime with a microphone: portable `.wasm` apps,
per-OS hosts (WAMR interpreter + a miniaudio `record`/stream bridge).

## Layout

- `host/main.c` — WAMR embedding, native registration (module `"voica"`).
- `host/bridge.c` / `bridge.h` — the only native surface: capture to WAV
  and stream PCM chunks via miniaudio. `host/miniaudio.h` is vendored
  0.11.22.
- `app/recorder.c` — freestanding demo app (no libc, no WASI).
- `app/streamer.c` — freestanding streaming demo: pulls PCM chunks with
  `record_read`, reports each chunk's level and rough pitch, then cancels
  a second take mid-stream.
- `ape/` — the one-file route (Actually Portable Executable):
  `launcher.c` extracts the matching host (and the chosen demo) from the
  ZIP appended to the file, then runs it on the demo the first word names
  (`stream`; `record` is optional) or on the `.wasm` path it is given. It
  answers
  `--help` and `--version` itself — the version is baked in by
  `gen_version.py` from the packed host's own answer — so neither needs
  an extraction or a writable cache dir; its option block repeats
  `host/main.c` — keep them in step; `gen_version.py` writes the version
  header the launcher prints, and the build appends the binaries in
  `ape/payloads/` to the compiled APE as a ZIP, using Cosmopolitan's own
  `zip` (stock zip writes offsets `/zip` cannot read); the launcher copies
  a payload out of `/zip/<name>` on each host run; `verify_wav.py` checks a
  recording's format/duration, `verify_stream.py` a streaming run's chunk
  log.
  Generated payloads, `cosmocc`, and `voica-all.com` are gitignored.
- `build.sh` / `build.bat` — fetch the pinned WAMR into `third_party/`,
  build host + the demo apps into `dist/`.
- `.github/workflows/build.yml` — the one build definition, callable only
  (`workflow_call`): the three hosts (macOS as one lipo'd universal
  binary), `recorder.wasm`, `streamer.wasm`, and `voica-all.com` packed
  from those same binaries, uploaded as artifacts. The Linux host is built
  on 22.04 so the binary's glibc floor stays old.
- `.github/workflows/release.yml` — calls `build.yml` and publishes its
  artifacts (including the APE) as a GitHub Release from a `v*` tag or a
  manual run.
- `.github/workflows/ape-test.yml` — calls `build.yml` and runs the
  `voica-all.com` it packed on Linux, Windows and macOS runners. Linux
  proves the positive path with a PulseAudio null sink and a 440 Hz tone,
  requiring a non-silent WAV at that frequency and chunked 440 Hz stream
  data plus a clean cancel from the host, the APE's embedded `stream`
  demo, and a caller-supplied `streamer.wasm` (which exercises the
  app-path form). Before Pulse starts, and on the no-device Windows/macOS
  runners, a machine without a capture device must fail loudly (no WAV)
  instead of writing a silent take. It also checks the CLI's exit codes
  and that the APE's `--help` option lines match the host's; a short take
  may still leave a shorter WAV.

## Rules

- The bridge is the contract: apps import `voica.record`,
  `voica.record_start`, `voica.record_read`, `voica.record_cancel`, and
  `voica.log` — nothing else. New capabilities go through the bridge
  deliberately, never as ad-hoc imports.
- Apps stay freestanding — no libc, no WASI. If an app needs a library,
  that's a design discussion, not a silent dependency.
- WAMR stays pinned and fetched, not vendored; the tag lives in
  `build.sh`, `build.bat`, `.github/workflows/build.yml`, and `README.md`
  — bump them all together.
- No absolute local paths in anything committed — repo-relative only.
- `--version` is the release tag, read with `git describe` when the host
  is configured (`host/CMakeLists.txt`); the `v` is stripped, and
  `-DVOICA_VERSION` pins it — the release workflow passes the tag it
  publishes, since a manual dispatch builds before that tag exists.
  There is no version constant to bump, and a build without git history
  says `unknown`. The APE answers `--version` from the same answer, read
  from the packed Linux host and baked into `payload_version.h` at pack
  time, so it never extracts a host just to print the version.
- Commit messages carry no AI attribution: no `Generated with` line, no
  `Co-Authored-By` trailer. Pushed history is permanent, and stripping a
  footer later means rewriting every commit that carries it.
- The host, app, and APE builds live only in
  `.github/workflows/build.yml`; the release and the APE test consume its
  artifacts, so there is one packer. Each host is started before upload;
  the APE test runs the `voica-all.com` that packer builds, while a Release
  run packs its own. Don't copy build or packing steps into a caller.
- Verify by running the loop: build, `cd dist`, run `./voica recorder.wasm`,
  and check the WAV's format and duration. `./voica streamer.wasm
  --seconds 2` exercises the stream imports end to end.
