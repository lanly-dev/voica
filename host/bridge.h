#ifndef VOICA_BRIDGE_H
#define VOICA_BRIDGE_H

#include <stdio.h>

/* The longest take the bridge writes, and the range the host's command
   line accepts. One owner so the CLI and the bridge cannot drift. */
#define VOICA_MAX_SECONDS 3600

/* The host's hardware bridge. File recording: record `seconds` of audio
   (clamped to 1..VOICA_MAX_SECONDS) from the default capture device to a
   mono 16-bit WAV file at `outputPath`, at 16 kHz — miniaudio converts
   whatever rate the hardware runs at into the requested rate, and the
   header is written from the rate the frames are actually delivered at,
   so the file cannot claim a tempo its samples do not have. Returns 0 on
   success, non-zero when no usable take was written: 1 = could not open
   the output or the capture device (or the take was interrupted: the WAV
   is patched and playable, just unfinished), 2 = capture stopped short of
   the requested frame budget (the WAV is valid but shorter than asked).
   Implemented on miniaudio (WASAPI / CoreAudio / ALSA-Pulse). */
int voica_bridge_record(const char *outputPath, int seconds);

/* Streaming capture into app-owned memory. Only one stream can be active.
   voica_bridge_stream_start() clamps `seconds` the same way and starts
   capture into a host ring; the output override does not apply.
   voica_bridge_stream_read() blocks until PCM is available, then copies
   whole 16 kHz mono s16 frames into `buffer` and returns the byte count
   (> 0), 0 when the take is complete, or -1 on failure. The app runs
   between reads, so it can inspect samples, react, or cancel. The audio
   callback only fills the ring; it never calls into WASM. */
int voica_bridge_stream_start(int seconds);
int voica_bridge_stream_read(void *buffer, int maxBytes);
int voica_bridge_stream_cancel(void);

/* Host command-line overrides, set by main() before the app runs. They
   let the person running the host — not the app — choose the take:
   - seconds override: record this many seconds instead of the app's
     request (-1 = no override, the default; the host validates the value
     to 1..VOICA_MAX_SECONDS before setting it).
   - output override: write to this path instead of the app's path
     (NULL = no override, the default). The pointer is not copied, so it
     must outlive the call. */
void voica_bridge_set_seconds_override(int seconds);
void voica_bridge_set_output_override(const char *path);

/* Capture devices (`--device`). voica_bridge_list_devices() prints the
   devices this machine can capture from and returns how many there are,
   or -1 when the audio backend could not be initialized; 0 means the
   machine has no input at all. Listing only: recordings use the system
   default device. */
int voica_bridge_list_devices(void);

/* Ctrl-C: install a handler that stops the active take at the next tick
   and lets the recorder patch the WAV header, so an interrupted file is
   playable instead of claiming zero bytes. Recording ends with exit
   status 1: the take is real but unfinished. */
void voica_bridge_install_signal_handlers(void);

/* UTF-8 file paths on every OS. Windows' fopen()/remove() take ANSI
   codepage paths, so the host routes every path through these, which
   widen it to UTF-16 there and call fopen()/remove() directly elsewhere. */
FILE *voica_host_fopen(const char *path, const char *mode);
int voica_host_remove(const char *path);

#endif
