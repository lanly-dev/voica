/*
 * The Voica host's audio bridge — the per-OS native code behind the file
 * recorder and the streaming PCM API apps get. Built on miniaudio
 * (vendored single header): WASAPI on Windows, CoreAudio on macOS,
 * ALSA/PulseAudio on Linux. The WAV file is written by hand (fixed 44-byte
 * PCM header, sizes patched at close): in miniaudio 0.11.22 the WAV encoder backend
 * lives under the decoding gate, so MA_NO_DECODING silently removes it —
 * writing the one fixed format directly keeps every size trim on.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

/* Capture only — keep everything else out of the binary. */
#define MA_NO_DECODING
#define MA_NO_NODE_GRAPH
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_GENERATION
/* A recorder must not fall back to the null backend: it hands back silent
 * frames, which would turn "no microphone" into a successful-looking
 * WAV. Without it, ma_device_init() fails and the bridge reports the
 * missing device instead of writing a silent take. */
#define MA_NO_NULL
/* WASAPI is the only Windows backend this host documents: miniaudio's
 * dispatch table would otherwise keep DirectSound and WinMM in the binary,
 * which cost 44 KB and are not part of the contract. Linux keeps all of
 * its backends (JACK, sndio, audio(4) included) because trimming it saves
 * only 4 KB; macOS has no other backend to remove. */
#if defined(_WIN32)
#define MA_ENABLE_ONLY_SPECIFIC_BACKENDS
#define MA_ENABLE_WASAPI
#endif
#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"

#include "bridge.h"

#define SAMPLE_RATE 16000
#define CHANNELS 1
#define BITS_PER_SAMPLE 16
#define BLOCK_ALIGN (CHANNELS * BITS_PER_SAMPLE / 8)

/* ---- file paths (UTF-8 everywhere) ---- */

#ifdef _WIN32
/* fopen()/remove() take an ANSI-codepage path on Windows, so a UTF-8
 * name — from --out or from the app — becomes mojibake or "not found"
 * for any character outside the local codepage. The host keeps every
 * path as UTF-8 and widens it here, at the one place that touches the OS. */
static wchar_t *wide_from_utf8(const char *text) {
    int need = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
    if (need <= 0) return NULL;
    wchar_t *wide = (wchar_t *)malloc((size_t)need * sizeof(wchar_t));
    if (wide == NULL) return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, text, -1, wide, need) <= 0) {
        free(wide);
        return NULL;
    }
    return wide;
}
#endif

FILE *voica_host_fopen(const char *path, const char *mode) {
#ifdef _WIN32
    wchar_t *widePath = wide_from_utf8(path);
    wchar_t *wideMode = wide_from_utf8(mode);
    FILE *pFile = (widePath != NULL && wideMode != NULL) ? _wfopen(widePath, wideMode) : NULL;
    free(widePath);
    free(wideMode);
    return pFile;
#else
    return fopen(path, mode);
#endif
}

int voica_host_remove(const char *path) {
#ifdef _WIN32
    wchar_t *widePath = wide_from_utf8(path);
    int rc = (widePath != NULL) ? _wremove(widePath) : -1;
    free(widePath);
    return rc;
#else
    return remove(path);
#endif
}

/* ---- Ctrl-C ---- */

/* The handler only raises a flag: the capture loops poll it and take the
 * same stop/patch/close path as a finished take, so an interrupted WAV is
 * a playable file rather than a 44-byte header claiming zero samples. */
static volatile sig_atomic_t g_interrupted = 0;

static void on_interrupt(int sig) {
    (void)sig;
    g_interrupted = 1;
}

void voica_bridge_install_signal_handlers(void) {
    signal(SIGINT, on_interrupt);
#ifdef SIGBREAK
    signal(SIGBREAK, on_interrupt); /* Ctrl-Break: Windows' other interrupt */
#endif
#ifdef SIGTERM
    signal(SIGTERM, on_interrupt);  /* kill, and a launcher shutting down */
#endif
}

/* ---- capture devices ---- */

/* --device answers "what could I record from?", so it opens the backend
 * long enough to ask and closes it again. Recording keeps using
 * miniaudio's implicit default context: one init path, the one every
 * host already exercises. */
int voica_bridge_list_devices(void) {
    ma_context context;
    ma_result result = ma_context_init(NULL, 0, NULL, &context);
    if (result != MA_SUCCESS) {
        fprintf(stderr, "voica: cannot look for capture devices: %s\n", ma_result_description(result));
        return -1;
    }

    ma_device_info *pInfos = NULL;
    ma_uint32 count = 0;
    result = ma_context_get_devices(&context, NULL, NULL, &pInfos, &count);
    if (result != MA_SUCCESS) {
        fprintf(stderr, "voica: cannot list capture devices: %s\n", ma_result_description(result));
        ma_context_uninit(&context);
        return -1;
    }

    if (count == 0) {
        fprintf(stderr, "voica: no capture devices found\n");
    } else {
        printf("capture devices:\n");
        for (ma_uint32 i = 0; i < count; i++) {
            printf("  [%u] %s%s\n", (unsigned)i, pInfos[i].name,
                   pInfos[i].isDefault ? " (system default)" : "");
        }
        fflush(stdout);
    }
    ma_context_uninit(&context);
    return (int)count;
}

/* Why the device did not open. A permission denial is not a missing
 * device: macOS (and Windows) refuse access to the microphone and the
 * old "no capture device available" message sent people looking for
 * hardware that was there all along. */
static void report_device_init_failure(ma_result result) {
    if (result == MA_ACCESS_DENIED) {
#if defined(__APPLE__)
        fprintf(stderr, "voica: microphone access denied: allow this app in System Settings > Privacy & Security > Microphone, then run it again\n");
#elif defined(_WIN32)
        fprintf(stderr, "voica: microphone access denied: allow apps to use the microphone in Settings > Privacy & security > Microphone, then run it again\n");
#else
        fprintf(stderr, "voica: microphone access denied: check this process's access to the audio device\n");
#endif
        return;
    }
    fprintf(stderr, "voica: no capture device available: %s\n", ma_result_description(result));
}

typedef struct {
    FILE *pFile;
    /* Written by the capture callback, read by the record loop: the loop
     * stops on this count, not on wall-clock time (see below). */
    volatile ma_uint64 framesWritten;
    /* Exact frame budget for this take: seconds * the client rate the
     * frames are delivered at (see voica_bridge_record). */
    ma_uint64 targetFrames;
} wav_writer;

#define STREAM_RING_BYTES (64 * 1024)
#define STREAM_POLL_MS 5

/* A pull-based capture session. The audio callback owns the write side of
 * the ring; record_read() owns the read side. The mutex is the only shared
 * state between them. The ring is deliberately small (about two seconds
 * at 16 kHz): a streaming app is expected to consume chunks as they
 * arrive, and an app that falls behind gets a loud failure, not silently
 * dropped samples. */
typedef struct {
    ma_device device;
    ma_mutex lock;
    unsigned char *pRing;
    ma_uint32 ringSize;   /* bytes */
    ma_uint32 ringRead;   /* bytes */
    ma_uint32 ringWrite;  /* bytes */
    ma_uint64 framesCaptured;
    ma_uint64 targetFrames;
    ma_uint32 sampleRate;
    int timeoutMs;
    int done;
    int failed;
    int failureReason;    /* 1 = ring overflow, 2 = capture stopped short */
    int cancelled;
} stream_session;

/* Host command-line overrides (see bridge.h). */
static int g_seconds_override = -1;
static const char *g_output_override = NULL;
static stream_session *g_stream = NULL;

void voica_bridge_set_seconds_override(int seconds) { g_seconds_override = seconds; }
void voica_bridge_set_output_override(const char *path) { g_output_override = path; }

static void write_u32le(FILE *pFile, ma_uint32 value) {
    unsigned char bytes[4];
    bytes[0] = (unsigned char)(value & 0xFF);
    bytes[1] = (unsigned char)((value >> 8) & 0xFF);
    bytes[2] = (unsigned char)((value >> 16) & 0xFF);
    bytes[3] = (unsigned char)((value >> 24) & 0xFF);
    fwrite(bytes, 1, 4, pFile);
}

static void write_u16le(FILE *pFile, ma_uint16 value) {
    unsigned char bytes[2];
    bytes[0] = (unsigned char)(value & 0xFF);
    bytes[1] = (unsigned char)((value >> 8) & 0xFF);
    fwrite(bytes, 1, 2, pFile);
}

/* The header is written once the device is up, because `sampleRate` is
 * the client rate miniaudio delivers frames at — the rate the PCM in
 * this file really is. */
static void wav_write_header(FILE *pFile, ma_uint32 sampleRate) {
    fwrite("RIFF", 1, 4, pFile);
    write_u32le(pFile, 0); /* RIFF chunk size, patched at close */
    fwrite("WAVE", 1, 4, pFile);
    fwrite("fmt ", 1, 4, pFile);
    write_u32le(pFile, 16);
    write_u16le(pFile, 1); /* PCM */
    write_u16le(pFile, CHANNELS);
    write_u32le(pFile, sampleRate);
    write_u32le(pFile, sampleRate * BLOCK_ALIGN);
    write_u16le(pFile, BLOCK_ALIGN);
    write_u16le(pFile, BITS_PER_SAMPLE);
    fwrite("data", 1, 4, pFile);
    write_u32le(pFile, 0); /* data size, patched at close */
}

static void wav_patch_sizes(wav_writer *pWriter) {
    ma_uint32 dataSize = (ma_uint32)(pWriter->framesWritten * BLOCK_ALIGN);
    fseek(pWriter->pFile, 4, SEEK_SET);
    write_u32le(pWriter->pFile, 36 + dataSize);
    fseek(pWriter->pFile, 40, SEEK_SET);
    write_u32le(pWriter->pFile, dataSize);
}

static void sleep_ms(unsigned int ms) {
#ifdef _WIN32
    Sleep(ms);
#else
    usleep(ms * 1000);
#endif
}

static void on_data(ma_device *pDevice, void *pOutput, const void *pInput, ma_uint32 frameCount) {
    wav_writer *pWriter = (wav_writer *)pDevice->pUserData;
    (void)pOutput;
    if (pWriter != NULL && pInput != NULL) {
        /* Clamp the write to the remaining budget so the file holds
         * exactly targetFrames, never a partial callback chunk more. */
        ma_uint64 framesToWrite = frameCount;
        if (pWriter->targetFrames > 0 && pWriter->framesWritten < pWriter->targetFrames) {
            ma_uint64 remaining = pWriter->targetFrames - pWriter->framesWritten;
            if (framesToWrite > remaining) {
                framesToWrite = remaining;
            }
        } else if (pWriter->targetFrames > 0) {
            framesToWrite = 0;
        }
        if (framesToWrite > 0) {
            pWriter->framesWritten += fwrite(pInput, BLOCK_ALIGN, (size_t)framesToWrite, pWriter->pFile);
        }
    }
}

static ma_uint32 stream_ring_used(const stream_session *pSession) {
    if (pSession->ringWrite >= pSession->ringRead) {
        return pSession->ringWrite - pSession->ringRead;
    }
    return pSession->ringSize - (pSession->ringRead - pSession->ringWrite);
}

static void report_stream_failure(const stream_session *pSession) {
    if (pSession->failureReason == 1) {
        fprintf(stderr, "voica: capture buffer overflow; the app read too slowly\n");
        return;
    }
    fprintf(stderr, "voica: capture stopped short: %llu of %llu frames (%.2f s of %.2f s)\n",
            (unsigned long long)pSession->framesCaptured,
            (unsigned long long)pSession->targetFrames,
            (double)pSession->framesCaptured / (double)pSession->sampleRate,
            (double)pSession->targetFrames / (double)pSession->sampleRate);
}

/* Stop the device before tearing down the state it is still using. The
 * caller must not hold the session lock here: the capture callback takes
 * it, and ma_device_stop waits for that callback to finish. */
static int stream_finish(stream_session *pSession, int result) {
    if (g_stream == pSession) {
        g_stream = NULL;
    }
    ma_device_stop(&pSession->device);
    ma_device_uninit(&pSession->device);
    ma_mutex_uninit(&pSession->lock);
    free(pSession->pRing);
    free(pSession);
    return result;
}

static void on_stream_data(ma_device *pDevice, void *pOutput, const void *pInput, ma_uint32 frameCount) {
    stream_session *pSession = (stream_session *)pDevice->pUserData;
    (void)pOutput;
    if (pSession == NULL || pInput == NULL || frameCount == 0) {
        return;
    }

    ma_mutex_lock(&pSession->lock);
    if (!pSession->done && !pSession->failed && !pSession->cancelled) {
        ma_uint64 remaining = pSession->targetFrames - pSession->framesCaptured;
        ma_uint64 framesToWrite = frameCount;
        if (framesToWrite > remaining) {
            framesToWrite = remaining;
        }
        if (framesToWrite > 0) {
            ma_uint64 bytesNeeded = framesToWrite * BLOCK_ALIGN;
            ma_uint32 used = stream_ring_used(pSession);
            ma_uint32 freeBytes = used <= pSession->ringSize - BLOCK_ALIGN
                                      ? pSession->ringSize - used - BLOCK_ALIGN
                                      : 0;
            if (bytesNeeded > freeBytes) {
                pSession->failed = 1;
                pSession->failureReason = 1;
            } else {
                ma_uint32 bytes = (ma_uint32)bytesNeeded;
                ma_uint32 first = pSession->ringSize - pSession->ringWrite;
                if (first > bytes) {
                    first = bytes;
                }
                memcpy(pSession->pRing + pSession->ringWrite, pInput, first);
                if (bytes > first) {
                    memcpy(pSession->pRing, (const unsigned char *)pInput + first, bytes - first);
                }
                pSession->ringWrite = (pSession->ringWrite + bytes) % pSession->ringSize;
                pSession->framesCaptured += framesToWrite;
                if (pSession->framesCaptured >= pSession->targetFrames) {
                    pSession->done = 1;
                }
            }
        }
    }
    ma_mutex_unlock(&pSession->lock);
}

int voica_bridge_stream_start(int seconds) {
    if (g_stream != NULL) {
        fprintf(stderr, "voica: a capture stream is already active\n");
        return 1;
    }

    if (g_seconds_override > 0) seconds = g_seconds_override;
    if (seconds < 1) seconds = 1;
    if (seconds > VOICA_MAX_SECONDS) seconds = VOICA_MAX_SECONDS;

    /* Same reason as voica_bridge_record: the app's request is not
     * necessarily the take, and the stream has no file to show it. */
    printf("voica: streaming %d second%s\n", seconds, seconds == 1 ? "" : "s");
    fflush(stdout);

    stream_session *pSession = (stream_session *)calloc(1, sizeof(*pSession));
    if (pSession == NULL) {
        fprintf(stderr, "voica: out of memory starting capture stream\n");
        return 1;
    }
    if (ma_mutex_init(&pSession->lock) != MA_SUCCESS) {
        fprintf(stderr, "voica: failed to initialize capture lock\n");
        free(pSession);
        return 1;
    }
    pSession->pRing = (unsigned char *)malloc(STREAM_RING_BYTES);
    if (pSession->pRing == NULL) {
        fprintf(stderr, "voica: out of memory allocating capture ring\n");
        ma_mutex_uninit(&pSession->lock);
        free(pSession);
        return 1;
    }
    pSession->ringSize = STREAM_RING_BYTES;

    ma_device_config deviceConfig = ma_device_config_init(ma_device_type_capture);
    deviceConfig.capture.format = ma_format_s16;
    deviceConfig.capture.channels = CHANNELS;
    deviceConfig.sampleRate = SAMPLE_RATE;
    deviceConfig.dataCallback = on_stream_data;
    deviceConfig.pUserData = pSession;

    ma_result initResult = ma_device_init(NULL, &deviceConfig, &pSession->device);
    if (initResult != MA_SUCCESS) {
        report_device_init_failure(initResult);
        free(pSession->pRing);
        ma_mutex_uninit(&pSession->lock);
        free(pSession);
        return 1;
    }

    pSession->sampleRate = pSession->device.sampleRate;
    if (pSession->sampleRate == 0) {
        fprintf(stderr, "voica: capture device reported no sample rate\n");
        ma_device_uninit(&pSession->device);
        free(pSession->pRing);
        ma_mutex_uninit(&pSession->lock);
        free(pSession);
        return 1;
    }
    if (pSession->sampleRate != SAMPLE_RATE) {
        fprintf(stderr, "voica: streaming at %u Hz, not %u Hz\n",
                (unsigned)pSession->sampleRate, (unsigned)SAMPLE_RATE);
    }
    pSession->targetFrames = (ma_uint64)seconds * pSession->sampleRate;
    pSession->timeoutMs = seconds * 3000 + 2000;

    if (ma_device_start(&pSession->device) != MA_SUCCESS) {
        fprintf(stderr, "voica: failed to start capture device\n");
        ma_device_uninit(&pSession->device);
        free(pSession->pRing);
        ma_mutex_uninit(&pSession->lock);
        free(pSession);
        return 1;
    }

    g_stream = pSession;
    return 0;
}

int voica_bridge_stream_read(void *buffer, int maxBytes) {
    stream_session *pSession = g_stream;
    if (pSession == NULL) {
        return -1;
    }
    if (buffer == NULL || maxBytes < BLOCK_ALIGN) {
        return -1;
    }

    ma_uint32 maxBytes32 = (ma_uint32)maxBytes;
    int waitedMs = 0;
    for (;;) {
        ma_mutex_lock(&pSession->lock);
        ma_uint32 used = stream_ring_used(pSession);
        if (used > 0) {
            ma_uint32 bytes = used < maxBytes32 ? used : maxBytes32;
            bytes -= bytes % BLOCK_ALIGN;
            if (bytes == 0) {
                ma_mutex_unlock(&pSession->lock);
                return -1;
            }
            ma_uint32 first = pSession->ringSize - pSession->ringRead;
            if (first > bytes) {
                first = bytes;
            }
            memcpy(buffer, pSession->pRing + pSession->ringRead, first);
            if (bytes > first) {
                memcpy((unsigned char *)buffer + first, pSession->pRing, bytes - first);
            }
            pSession->ringRead = (pSession->ringRead + bytes) % pSession->ringSize;
            ma_mutex_unlock(&pSession->lock);
            return (int)bytes;
        }
        if (pSession->failed) {
            int result = -1;
            ma_mutex_unlock(&pSession->lock);
            report_stream_failure(pSession);
            return stream_finish(pSession, result);
        }
        if (pSession->done) {
            ma_mutex_unlock(&pSession->lock);
            return stream_finish(pSession, 0);
        }
        ma_mutex_unlock(&pSession->lock);

        if (g_interrupted) {
            fprintf(stderr, "voica: interrupted\n");
            return stream_finish(pSession, -1);
        }

        if (waitedMs >= pSession->timeoutMs) {
            ma_mutex_lock(&pSession->lock);
            pSession->failed = 1;
            pSession->failureReason = 2;
            ma_mutex_unlock(&pSession->lock);
            report_stream_failure(pSession);
            return stream_finish(pSession, -1);
        }
        sleep_ms(STREAM_POLL_MS);
        waitedMs += STREAM_POLL_MS;
    }
}

int voica_bridge_stream_cancel(void) {
    stream_session *pSession = g_stream;
    if (pSession == NULL) {
        return 0;
    }
    ma_mutex_lock(&pSession->lock);
    pSession->cancelled = 1;
    ma_mutex_unlock(&pSession->lock);
    return stream_finish(pSession, 0);
}

int voica_bridge_record(const char *outputPath, int seconds) {
    if (g_stream != NULL) {
        fprintf(stderr, "voica: a capture stream is already active\n");
        return 1;
    }
    /* Host overrides win over the app's request (see bridge.h). */
    if (g_output_override != NULL) outputPath = g_output_override;
    if (g_seconds_override > 0) seconds = g_seconds_override;
    if (seconds < 1) seconds = 1;
    if (seconds > VOICA_MAX_SECONDS) seconds = VOICA_MAX_SECONDS;

    /* The app cannot see the overrides, so say what this take resolved to:
     * this is the only line naming the file and duration the caller will
     * get when --seconds or --out is in play. Printed before the device is
     * opened, so a machine with no microphone still says what it tried. */
    printf("voica: recording %d second%s to %s\n", seconds,
           seconds == 1 ? "" : "s", outputPath);
    fflush(stdout);

    wav_writer writer;
    memset(&writer, 0, sizeof(writer));

    ma_device device;
    ma_device_config deviceConfig = ma_device_config_init(ma_device_type_capture);
    deviceConfig.capture.format = ma_format_s16;
    deviceConfig.capture.channels = CHANNELS;
    deviceConfig.sampleRate = SAMPLE_RATE;
    deviceConfig.dataCallback = on_data;
    deviceConfig.pUserData = &writer;

    ma_result initResult = ma_device_init(NULL, &deviceConfig, &device);
    if (initResult != MA_SUCCESS) {
        report_device_init_failure(initResult);
        return 1;
    }

    /* The header must state what the frames in this file really are.
     * miniaudio converts the device's internal rate into the client rate
     * (device.sampleRate) before the callback sees a frame, so this is
     * the rate of the data we write — and it is what the file is
     * labelled with. bridge.c asks for SAMPLE_RATE (16 kHz), so miniaudio
     * resamples whatever the hardware runs at into 16 kHz and the header
     * is 16 kHz on every device that initializes; reading the field back
     * rather than hard-coding it means a future change to the request
     * can never leave the header lying about the data. Budget the take in
     * the same rate so `seconds` still means seconds. */
    ma_uint32 sampleRate = device.sampleRate;
    if (sampleRate == 0) {
        /* Never guess a rate: a header with an invented rate is exactly
         * the silent wrong-tempo file this function must not produce. */
        fprintf(stderr, "voica: capture device reported no sample rate\n");
        ma_device_uninit(&device);
        return 1;
    }
    if (sampleRate != SAMPLE_RATE) {
        fprintf(stderr, "voica: capturing at %u Hz; writing a %u Hz WAV\n",
                (unsigned)sampleRate, (unsigned)sampleRate);
    }
    writer.targetFrames = (ma_uint64)seconds * sampleRate;

    writer.pFile = voica_host_fopen(outputPath, "wb");
    if (writer.pFile == NULL) {
        fprintf(stderr, "voica: cannot open output file: %s\n", outputPath);
        ma_device_uninit(&device);
        return 1;
    }
    wav_write_header(writer.pFile, sampleRate);

    if (ma_device_start(&device) != MA_SUCCESS) {
        fprintf(stderr, "voica: failed to start capture device\n");
        ma_device_uninit(&device);
        fclose(writer.pFile);
        voica_host_remove(outputPath);
        return 1;
    }

    /* Stop on FRAMES, not on wall-clock time. A capture device is free
     * to deliver frames faster or slower than real time — the mic-less
     * macOS runners free-ran, turning a 3 s wait into 4.74 s / 4.50 s of
     * frames, so the old sleep-for-N-seconds loop wrote files longer than
     * the take. Waiting for exactly seconds * sampleRate frames makes the
     * file exactly `seconds` long whatever speed the device delivers at.
     * The wall-clock cap (3x the take, plus a 2 s grace) is only a safety
     * net so a stalled device can never hang the host forever; if it
     * trips, the file is short and the call reports failure (see below). */
    int waitedMs = 0;
    int timeoutMs = seconds * 3000 + 2000;
    while (writer.framesWritten < writer.targetFrames && waitedMs < timeoutMs && !g_interrupted) {
        sleep_ms(10);
        waitedMs += 10;
    }

    ma_device_stop(&device);
    ma_device_uninit(&device);
    wav_patch_sizes(&writer);
    fclose(writer.pFile);

    if (g_interrupted) {
        /* Ctrl-C: the frames captured so far were written and the header
         * was patched above, so the file plays. It is still a take that
         * did not finish, so the exit status says failure. */
        fprintf(stderr, "voica: interrupted: kept %.2f s of %d s in %s (the WAV is valid)\n",
                (double)writer.framesWritten / (double)sampleRate, seconds, outputPath);
        return 1;
    }

    /* A take that ends before its budget is a failed take, not a short
     * success: the WAV is valid but shorter than the app (or the person
     * running the host) asked for, and the app must not report it as
     * done. This also catches a disk that accepted fewer frames than the
     * callback counted. */
    if (writer.framesWritten < writer.targetFrames) {
        fprintf(stderr, "voica: capture stopped short: %llu of %llu frames (%.2f s of %d s)\n",
                (unsigned long long)writer.framesWritten,
                (unsigned long long)writer.targetFrames,
                (double)writer.framesWritten / (double)sampleRate, seconds);
        return 2;
    }
    return 0;
}
