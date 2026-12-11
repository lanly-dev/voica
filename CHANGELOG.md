# Changelog

Notable changes to Voica. Versions match the Git tags.

## v0.0.5 - 2026-12-11

### Changed

- Release hosts built with GCC or Clang use size-first flags: `-Os`, one
  section per function and data, `gc-sections` (`dead_strip` on Apple),
  no unwind tables and LTO. The stripped Linux host is about 189 KB
  (was 574 KB).
- The Windows host keeps only the WASAPI audio backend, dropping
  DirectSound and WinMM. It is about 314 KB (was 359 KB in the local
  MSVC build). Linux keeps all of its backends (JACK, sndio and audio(4)
  included); macOS keeps CoreAudio.
- The APE carries its hosts and demos in the executable's ZIP area and
  reads the matching host and demo from `/zip/<name>`.
- If both `--help` and `--version` are given, the first one wins. The
  launcher previously preferred `--help`.
- The README explains that `--help` and `--version` need no extraction,
  while a host run extracts the host and the chosen demo each time.

### Fixed

- A failed APE extraction removes the partial file and names the entry
  and target path. A cache directory that cannot be created is now an
  error, not ignored.

## v0.0.4 - 2026-12-02

### Added

- The APE runs both demos (`record`, `stream`) and any `.wasm` path the
  caller gives it.
- The host says which take it will record, including the resolved seconds
  and output path.
- Download scripts for the latest release files.

### Changed

- Launcher help lines match the host's options, and the APE test checks
  them.

## v0.0.3 - 2026-12-02

### Added

- Streaming capture API (`record_start`, `record_read`, `record_cancel`)
  and the `streamer.wasm` demo.
- Host `--help`, `--version` and `--device`.
- `--version` reports the release tag the build was made from, and a
  release can pin the tag it publishes.
- One callable build definition for every host, both demos and the APE.

### Fixed

- A take stops at its frame budget, not wall-clock time; a short take is
  a failure, not a success.
- The WAV header uses the sample rate the frames are delivered at.
- Malformed take lengths are rejected.
- A machine without a capture device fails loudly and writes no WAV.

## v0.0.2 - 2026-11-26

### Added

- The one-file APE (`voica-all.com`), with `seconds` / `--seconds` and
  `--out` options, tested on Linux, Windows and macOS and shipped as a
  release file.
- The Linux host is built on Ubuntu 22.04 for an older glibc floor.

### Fixed

- The launcher starts the host directly, passes arguments unchanged and
  returns the host's exit status; a failed spawn exits 127.
- The bridge stops at the requested frame count, so a virtual device
  cannot make a take longer than requested.

## v0.0.1 - 2026-11-25

### Added

- Initial release: a WAMR host with a miniaudio recording bridge, per-OS
  hosts, a universal macOS host, the `recorder.wasm` demo, and the
  release workflow.
