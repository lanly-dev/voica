/*
 * Voica host — a tiny WebAssembly runtime with a microphone.
 *
 * The JVM pattern in miniature: apps are portable .wasm files that run
 * unchanged on every OS; the host is the per-OS part (WAMR interpreter +
 * the miniaudio bridge) that gives them the one hardware capability WASI
 * never standardized — recording audio.
 *
 * Usage: voica <app.wasm> [options]
 * Options (host-side overrides — they win over the app's request):
 *   <seconds>        bare number: record this many seconds (1..VOICA_MAX_SECONDS)
 *   --seconds <n>    same, spelled out
 *   --out <path>     write the WAV here instead of the app's path (record only)
 * Malformed options — zero, negative, non-numeric, out of range, or a
 * flag with no value — are rejected with a message and exit status 2.
 * The app must export `run()`. It may import from module "voica":
 *   record(path_ptr, path_len, seconds) -> i32   (0 = success)
 *   record_start(seconds) -> i32                 (0 = stream started)
 *   record_read(buf_ptr, buf_len) -> i32         (>0 bytes, 0 = done, -1 = error)
 *   record_cancel() -> i32                       (stop and discard)
 *   log(msg_ptr, msg_len)
 *
 * Exit status: 0 when the app ran and its last recording succeeded,
 * 1 when the app failed or its last recording did not, 2 on usage error.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wasm_export.h"
#include "bridge.h"

/* ---- native bridge functions (module "voica") ---- */

/* Status of the app's most recent file or stream recording. `voica` is
 * a recorder: an app that asked for a take and did not get one has not
 * done its job, so the process must not report success even though
 * run() returned. A started-but-unfinished stream stays pending (1). */
static int g_last_record_rc = 0;

static int32_t native_record(wasm_exec_env_t exec_env, const char *path, uint32_t path_len, int32_t seconds) {
    (void)exec_env;
    /* The app's string is not NUL-terminated — copy it out defensively. */
    char *buf = (char *)malloc((size_t)path_len + 1);
    if (buf == NULL) {
        g_last_record_rc = 1;
        return 1;
    }
    memcpy(buf, path, path_len);
    buf[path_len] = '\0';
    int rc = voica_bridge_record(buf, (int)seconds);
    free(buf);
    g_last_record_rc = rc;
    return rc;
}

static int32_t native_record_start(wasm_exec_env_t exec_env, int32_t seconds) {
    (void)exec_env;
    /* Starting is not finishing: leave the host's exit status pending until
     * record_read() reaches 0. An app that starts a stream and returns
     * without consuming or cancelling it has not produced a take. */
    g_last_record_rc = 1;
    return voica_bridge_stream_start((int)seconds);
}

static int32_t native_record_read(wasm_exec_env_t exec_env, char *buffer, uint32_t max_bytes) {
    (void)exec_env;
    int rc = voica_bridge_stream_read(buffer, (int)max_bytes);
    if (rc == 0) {
        g_last_record_rc = 0;
    } else if (rc < 0) {
        g_last_record_rc = 1;
    }
    return rc;
}

static int32_t native_record_cancel(wasm_exec_env_t exec_env) {
    (void)exec_env;
    voica_bridge_stream_cancel();
    /* Cancelling is an app decision, not a failed take. */
    g_last_record_rc = 0;
    return 0;
}

static void native_log(wasm_exec_env_t exec_env, const char *msg, uint32_t msg_len) {
    (void)exec_env;
    printf("[app] %.*s\n", (int)msg_len, msg);
    fflush(stdout);
}

static NativeSymbol voica_natives[] = {
    { "record", (void *)native_record, "(*~i)i", NULL },
    { "record_start", (void *)native_record_start, "(i)i", NULL },
    { "record_read", (void *)native_record_read, "(*~)i", NULL },
    { "record_cancel", (void *)native_record_cancel, "()i", NULL },
    { "log", (void *)native_log, "(*~)", NULL },
};

/* ---- host ---- */

static unsigned char *read_file(const char *path, long *out_size) {
    FILE *f = fopen(path, "rb");
    if (f == NULL) return NULL;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *buf = (unsigned char *)malloc((size_t)size);
    if (buf == NULL) {
        fclose(f);
        return NULL;
    }
    if (size > 0 && fread(buf, 1, (size_t)size, f) != (size_t)size) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *out_size = size;
    return buf;
}

/* ---- host command line ---- */

/* A take length the host accepts: a plain decimal number of seconds from
 * 1 to VOICA_MAX_SECONDS (the bridge's cap). Signs, spaces, trailing
 * junk and values past the cap are rejected here rather than left to
 * atoi(), which turns "10x" into 10 and "0" into something the `> 0`
 * override gate drops. */
static int parse_seconds(const char *text, int *outSeconds) {
    if (text == NULL || *text == '\0') return 0;
    int value = 0;
    for (const char *p = text; *p != '\0'; p++) {
        if (*p < '0' || *p > '9') return 0;
        value = value * 10 + (*p - '0');
        if (value > VOICA_MAX_SECONDS) return 0;
    }
    if (value < 1) return 0;
    *outSeconds = value;
    return 1;
}

static int reject_seconds(const char *text) {
    fprintf(stderr, "voica: invalid seconds: '%s' (expected 1-%d)\n", text, VOICA_MAX_SECONDS);
    return 2;
}

/* Does the flag at argv[i] have no value after it? A missing token, an
 * empty string, or another long flag all mean the value was left out; a
 * single-dash name (-take.wav) is a legitimate path. */
static int missing_value(int argc, char **argv, int i) {
    if (i + 1 >= argc) return 1;
    const char *value = argv[i + 1];
    return value[0] == '\0' || (value[0] == '-' && value[1] == '-');
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: voica <app.wasm> [seconds | --seconds <n>] [--out <path>]\n");
        fprintf(stderr, "       seconds: a whole number of seconds, 1-%d\n", VOICA_MAX_SECONDS);
        return 2;
    }

    /* Host-side recording options, applied through the bridge. Everything
     * here is validated: a bad value is a usage error, never something to
     * reinterpret or drop. */
    for (int i = 2; i < argc; i++) {
        int seconds = 0;

        if (strcmp(argv[i], "--seconds") == 0) {
            if (missing_value(argc, argv, i)) {
                fprintf(stderr, "voica: --seconds needs a value (expected 1-%d)\n", VOICA_MAX_SECONDS);
                return 2;
            }
            if (!parse_seconds(argv[++i], &seconds)) return reject_seconds(argv[i]);
            voica_bridge_set_seconds_override(seconds);
        } else if (strcmp(argv[i], "--out") == 0) {
            if (missing_value(argc, argv, i)) {
                fprintf(stderr, "voica: --out needs a path\n");
                return 2;
            }
            voica_bridge_set_output_override(argv[++i]);
        } else if (parse_seconds(argv[i], &seconds)) {
            voica_bridge_set_seconds_override(seconds);
        } else if (argv[i][0] != '-' || argv[i][1] == '\0') {
            /* A bare token is a take length, and it is malformed. */
            return reject_seconds(argv[i]);
        } else if (argv[i][1] >= '0' && argv[i][1] <= '9') {
            /* -5: a negative take length, not an unknown flag. */
            return reject_seconds(argv[i]);
        } else {
            fprintf(stderr, "voica: unknown option: %s\n", argv[i]);
            return 2;
        }
    }

    long wasm_size = 0;
    unsigned char *wasm_buf = read_file(argv[1], &wasm_size);
    if (wasm_buf == NULL) {
        fprintf(stderr, "voica: cannot read %s\n", argv[1]);
        return 1;
    }

    if (!wasm_runtime_init()) {
        fprintf(stderr, "voica: runtime init failed\n");
        free(wasm_buf);
        return 1;
    }
    if (!wasm_runtime_register_natives("voica", voica_natives,
                                       sizeof(voica_natives) / sizeof(voica_natives[0]))) {
        fprintf(stderr, "voica: failed to register native bridge\n");
        wasm_runtime_destroy();
        free(wasm_buf);
        return 1;
    }

    int exit_code = 1;
    char error_buf[256];
    wasm_module_t module = wasm_runtime_load(wasm_buf, (uint32_t)wasm_size, error_buf, sizeof(error_buf));
    if (module == NULL) {
        fprintf(stderr, "voica: load failed: %s\n", error_buf);
        goto done;
    }

    wasm_module_inst_t module_inst = wasm_runtime_instantiate(module, 64 * 1024, 16 * 1024,
                                                              error_buf, sizeof(error_buf));
    if (module_inst == NULL) {
        fprintf(stderr, "voica: instantiate failed: %s\n", error_buf);
        goto unload;
    }

    wasm_function_inst_t run_func = wasm_runtime_lookup_function(module_inst, "run");
    if (run_func == NULL) {
        fprintf(stderr, "voica: app does not export run()\n");
        goto deinstantiate;
    }

    wasm_exec_env_t exec_env = wasm_runtime_create_exec_env(module_inst, 64 * 1024);
    if (exec_env == NULL) {
        fprintf(stderr, "voica: exec env creation failed\n");
        goto deinstantiate;
    }

    if (wasm_runtime_call_wasm(exec_env, run_func, 0, NULL)) {
        exit_code = 0;
        /* The app returned, but a take it asked for failed. The bridge
         * has already logged why; make it visible to whoever scripted
         * `voica`, not just in the app's log. */
        if (g_last_record_rc != 0) {
            exit_code = 1;
        }
    } else {
        fprintf(stderr, "voica: app exception: %s\n", wasm_runtime_get_exception(module_inst));
    }
    /* An app may return without finishing a stream. Stop the capture thread
     * before tearing down WAMR; the pending take still counts as failed. */
    voica_bridge_stream_cancel();
    wasm_runtime_destroy_exec_env(exec_env);

deinstantiate:
    wasm_runtime_deinstantiate(module_inst);
unload:
    wasm_runtime_unload(module);
done:
    wasm_runtime_destroy();
    free(wasm_buf);
    return exit_code;
}
