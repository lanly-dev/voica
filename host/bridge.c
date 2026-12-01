/*
 * The Voica host's audio bridge — the per-OS native code behind the one
 * function apps get: voica.record(). Built on miniaudio (vendored single
 * header): WASAPI on Windows, CoreAudio on macOS, ALSA/PulseAudio on
 * Linux. The WAV file is written by hand (fixed 44-byte PCM header,
 * sizes patched at close): in miniaudio 0.11.22 the WAV encoder backend
 * lives under the decoding gate, so MA_NO_DECODING silently removes it —
 * writing the one fixed format directly keeps every size trim on.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"

#include "bridge.h"

#define SAMPLE_RATE 16000
#define CHANNELS 1
#define BITS_PER_SAMPLE 16
#define BLOCK_ALIGN (CHANNELS * BITS_PER_SAMPLE / 8)

typedef struct {
    FILE *pFile;
    /* Written by the capture callback, read by the record loop: the loop
     * stops on this count, not on wall-clock time (see below). */
    volatile ma_uint64 framesWritten;
    /* Exact frame budget for this take: seconds * the client rate the
     * frames are delivered at (see voica_bridge_record). */
    ma_uint64 targetFrames;
} wav_writer;

/* Host command-line overrides (see bridge.h). */
static int g_seconds_override = -1;
static const char *g_output_override = NULL;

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

int voica_bridge_record(const char *outputPath, int seconds) {
    /* Host overrides win over the app's request (see bridge.h). */
    if (g_output_override != NULL) outputPath = g_output_override;
    if (g_seconds_override > 0) seconds = g_seconds_override;
    if (seconds < 1) seconds = 1;
    if (seconds > VOICA_MAX_SECONDS) seconds = VOICA_MAX_SECONDS;

    wav_writer writer;
    memset(&writer, 0, sizeof(writer));

    ma_device device;
    ma_device_config deviceConfig = ma_device_config_init(ma_device_type_capture);
    deviceConfig.capture.format = ma_format_s16;
    deviceConfig.capture.channels = CHANNELS;
    deviceConfig.sampleRate = SAMPLE_RATE;
    deviceConfig.dataCallback = on_data;
    deviceConfig.pUserData = &writer;

    if (ma_device_init(NULL, &deviceConfig, &device) != MA_SUCCESS) {
        fprintf(stderr, "voica: no capture device available\n");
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

    writer.pFile = fopen(outputPath, "wb");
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
        remove(outputPath);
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
    while (writer.framesWritten < writer.targetFrames && waitedMs < timeoutMs) {
        sleep_ms(10);
        waitedMs += 10;
    }

    ma_device_stop(&device);
    ma_device_uninit(&device);
    wav_patch_sizes(&writer);
    fclose(writer.pFile);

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
