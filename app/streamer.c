/*
 * Voica streaming demo app — portable WebAssembly. This one .wasm file
 * runs unchanged on every Voica host (Windows, macOS, Linux); the host
 * supplies the microphone through the "voica" import module.
 *
 * Where recorder.c hands the host a path and waits, this app pulls the
 * audio itself: record_start(), a loop of blocking record_read() calls,
 * and record_cancel() when it has heard enough. Between reads it is the
 * app's own code that runs, so it inspects every chunk — level and rough
 * pitch — before asking for the next one. That is the whole point of the
 * streaming bridge: the app reacts to audio while capture continues.
 *
 * Freestanding: no libc, no WASI. Build:
 *   clang --target=wasm32 -nostdlib -O2 -ffreestanding -Wl,--no-entry \
 *         -Wl,--export=run -o streamer.wasm streamer.c
 */

__attribute__((import_module("voica"), import_name("record_start")))
int voica_record_start(int seconds);

__attribute__((import_module("voica"), import_name("record_read")))
int voica_record_read(void *buffer, int max_bytes);

__attribute__((import_module("voica"), import_name("record_cancel")))
int voica_record_cancel(void);

__attribute__((import_module("voica"), import_name("log")))
void voica_log(const char *msg, int msg_len);

#define SAMPLE_RATE 16000
#define TAKE_SECONDS 3
/* Read up to 2048 frames at a time. The bridge returns whatever is
   ready up to that cap, so the chunk sizes below are the host's, not
   this app's: a chunk is as big as the capture device made it. */
#define READ_FRAMES 2048

static short g_samples[READ_FRAMES];
static char g_line[160];

/* ---- tiny text helpers (no libc to lean on) ---- */

static int append_text(int at, const char *text, int len) {
    for (int i = 0; i < len && at < (int)sizeof(g_line); i++) {
        g_line[at++] = text[i];
    }
    return at;
}

/* append_text for a string literal, so lengths are never hand-counted. */
#define LOG_TEXT(at, literal) append_text((at), (literal), (int)(sizeof(literal) - 1))

static int append_uint(int at, unsigned value) {
    char digits[10];
    int count = 0;
    if (value == 0) {
        if (at < (int)sizeof(g_line)) g_line[at++] = '0';
        return at;
    }
    while (value > 0 && count < 10) {
        digits[count++] = (char)('0' + (value % 10));
        value /= 10;
    }
    while (count > 0 && at < (int)sizeof(g_line)) {
        g_line[at++] = digits[--count];
    }
    return at;
}

/* hundredths: 1234 -> "12.34" */
static int append_hundredths(int at, unsigned hundredths) {
    at = append_uint(at, hundredths / 100);
    if (at < (int)sizeof(g_line)) g_line[at++] = '.';
    unsigned fraction = hundredths % 100;
    if (at < (int)sizeof(g_line)) g_line[at++] = (char)('0' + fraction / 10);
    if (at < (int)sizeof(g_line)) g_line[at++] = (char)('0' + fraction % 10);
    return at;
}

static void log_line(int length) {
    voica_log(g_line, length);
}

/* ---- what the app does with each chunk ---- */

typedef struct {
    unsigned peak;       /* absolute peak sample */
    unsigned crossings;  /* sign changes, for a rough pitch estimate */
} chunk_stats;

/* Both numbers are integers on purpose: a freestanding app has no libm
 * and no printf, and the demo only needs a level and a pitch ballpark. */
static chunk_stats inspect(const short *samples, int frames) {
    chunk_stats stats = { 0, 0 };
    int lastSign = 0;
    for (int i = 0; i < frames; i++) {
        int value = samples[i];
        unsigned magnitude = value < 0 ? (unsigned)(-(int)value) : (unsigned)value;
        if (magnitude > stats.peak) stats.peak = magnitude;
        if (value != 0) {
            int sign = value < 0 ? -1 : 1;
            if (lastSign != 0 && sign != lastSign) stats.crossings++;
            lastSign = sign;
        }
    }
    return stats;
}

/* One take, read to the end. Returns the chunk count, or -1 if the
 * bridge reported a failure (no device, overrun, stalled capture). */
static int stream_take(int seconds, int *outFrames) {
    int startRc = voica_record_start(seconds);
    if (startRc != 0) {
        log_line(LOG_TEXT(0, "record_start failed — no stream"));
        return -1;
    }

    int at = LOG_TEXT(0, "streaming: requested ");
    at = append_uint(at, (unsigned)seconds);
    at = LOG_TEXT(at, " s, reading up to ");
    at = append_uint(at, (unsigned)sizeof(g_samples));
    at = LOG_TEXT(at, " bytes per read");
    log_line(at);

    int chunks = 0;
    int totalFrames = 0;
    int readRc = 0;
    while ((readRc = voica_record_read(g_samples, (int)sizeof(g_samples))) > 0) {
        int frames = readRc / 2;
        chunk_stats stats = inspect(g_samples, frames);
        /* crossings * rate / (2 * frames): sign changes per second are
         * twice the frequency of a simple tone. */
        unsigned hz = frames > 0
                          ? stats.crossings * (unsigned)SAMPLE_RATE / (2u * (unsigned)frames)
                          : 0;
        chunks++;
        totalFrames += frames;

        at = LOG_TEXT(0, "chunk ");
        at = append_uint(at, (unsigned)chunks);
        at = LOG_TEXT(at, ": bytes=");
        at = append_uint(at, (unsigned)readRc);
        at = LOG_TEXT(at, " frames=");
        at = append_uint(at, (unsigned)frames);
        at = LOG_TEXT(at, " peak=");
        at = append_uint(at, stats.peak * 100u / 32768u);
        at = LOG_TEXT(at, "% hz~");
        at = append_uint(at, hz);
        log_line(at);
    }

    if (readRc < 0) {
        log_line(LOG_TEXT(0, "record_read failed — take aborted"));
        *outFrames = totalFrames;
        return -1;
    }

    at = LOG_TEXT(0, "stream done: chunks=");
    at = append_uint(at, (unsigned)chunks);
    at = LOG_TEXT(at, " frames=");
    at = append_uint(at, (unsigned)totalFrames);
    at = LOG_TEXT(at, " seconds=");
    at = append_hundredths(at, (unsigned)((long long)totalFrames * 100 / SAMPLE_RATE));
    log_line(at);

    *outFrames = totalFrames;
    return chunks;
}

__attribute__((export_name("run")))
void run(void) {
    int frames = 0;
    int chunks = stream_take(TAKE_SECONDS, &frames);
    if (chunks < 0) {
        return;
    }

    /* Cancellation is an app decision: start a long take, hear two
     * chunks, and stop without waiting for the budget. The host must
     * not report the pending take as a failure afterwards. */
    int cancelRc = voica_record_start(30);
    if (cancelRc != 0) {
        log_line(LOG_TEXT(0, "record_start failed for the cancel demo"));
        return;
    }

    int read = 0;
    int heard = 0;
    while (heard < 2 && (read = voica_record_read(g_samples, (int)sizeof(g_samples))) > 0) {
        heard++;
    }
    if (read < 0) {
        log_line(LOG_TEXT(0, "record_read failed before cancel"));
        voica_record_cancel();
        return;
    }

    int at = LOG_TEXT(0, "cancelling after chunks=");
    at = append_uint(at, (unsigned)heard);
    log_line(at);

    int rc = voica_record_cancel();
    at = LOG_TEXT(0, "cancelled rc=");
    at = append_uint(at, (unsigned)(rc < 0 ? 0 : rc));
    at = LOG_TEXT(at, " — take discarded");
    log_line(at);
}
