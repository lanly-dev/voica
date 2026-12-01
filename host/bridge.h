#ifndef VOICA_BRIDGE_H
#define VOICA_BRIDGE_H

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
   the output or the capture device, 2 = capture stopped short of the
   requested frame budget (the WAV is valid but shorter than asked).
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

#endif
