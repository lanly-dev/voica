# AGENTS.md — Voica

Tiny WebAssembly runtime with a microphone: portable `.wasm` apps,
per-OS hosts (WAMR interpreter + a miniaudio `record` bridge).

## Layout

- `host/main.c` — WAMR embedding, native registration (module `"voica"`).
- `host/bridge.c` / `bridge.h` — the only native surface: capture to WAV
  via miniaudio. `host/miniaudio.h` is vendored 0.11.22.
- `app/recorder.c` — freestanding demo app (no libc, no WASI).
- `ape/` — the one-file route (Actually Portable Executable):
  `launcher.c` embeds the three hosts + `recorder.wasm`, then extracts and
  runs the matching host; `gen_payloads.py` turns the binaries in
  `ape/payloads/` into `payloads.h`, and `verify_wav.py` checks a
  recording's format/duration. Generated payloads, `cosmocc`, and
  `voica-all.com` are gitignored.
- `build.sh` / `build.bat` — fetch the pinned WAMR into `third_party/`,
  build host + app into `dist/`.
- `.github/workflows/build.yml` — the one build definition, callable only
  (`workflow_call`): the three hosts (macOS as one lipo'd universal
  binary) and `recorder.wasm`, uploaded as artifacts. The Linux host is
  built on 22.04 so the binary's glibc floor stays old.
- `.github/workflows/release.yml` — calls `build.yml`, packs the same
  artifacts into `voica-all.com`, and publishes them (plus the APE) as a
  GitHub Release from a `v*` tag or a manual run.
- `.github/workflows/ape-test.yml` — calls `build.yml`, packs the same
  artifacts into `voica-all.com`, and runs it on Linux, Windows and macOS
  runners, checking the WAV and the CLI's exit codes.

## Rules

- The bridge is the contract: apps import `voica.record` / `voica.log`
  and nothing else. New capabilities go through the bridge deliberately,
  never as ad-hoc imports.
- Apps stay freestanding — no libc, no WASI. If an app needs a library,
  that's a design discussion, not a silent dependency.
- WAMR stays pinned and fetched, not vendored; the tag lives in
  `build.sh`, `build.bat`, `.github/workflows/build.yml`, and `README.md`
  — bump them all together.
- No absolute local paths in anything committed — repo-relative only.
- Commit messages carry no AI attribution: no `Generated with` line, no
  `Co-Authored-By` trailer. Pushed history is permanent, and stripping a
  footer later means rewriting every commit that carries it.
- The host and app builds live only in `.github/workflows/build.yml`; the
  release and the APE test consume its artifacts, so the binary users
  download is the one CI tested. Don't copy build steps into a caller. The
  APE packer is the one duplicate: both workflows pack `voica-all.com`
  from those same artifacts.
- Verify by running the loop: build, `cd dist`, run `./voica recorder.wasm`,
  and check the WAV's format and duration.
