/*
 * The browser's side of ACHost. The functions named js_* are in library.js.
 * They are proxied to the thread that loaded the module without waiting for
 * it, and run there in the order they were called in.
 */
#include <emscripten.h>
#include <libavutil/log.h>
#include <libavutil/mem.h>

#include "core.h"

extern void js_read(int id, int slot, double pos, uint8_t *data, int size);
extern void js_output(int id, int stream, uint8_t *data, int size);
extern void js_event(int id, int event);

static void host_read(void *opaque, int slot, int64_t pos, uint8_t *data, int size)
{
    js_read((intptr_t)opaque, slot, pos, data, size);
}

static void host_output(void *opaque, int stream, uint8_t *data, int size)
{
    js_output((intptr_t)opaque, stream, data, size);
}

static void host_event(void *opaque, int event)
{
    js_event((intptr_t)opaque, event);
}

/* Positions are doubles here: exact up to 2^53, and simpler than BigInt. */
EMSCRIPTEN_KEEPALIVE
ACContext *wasm_open(int id, double size, int seekable, const char *name,
                     const char *format, int sample_rate, int channels)
{
    const ACHost host = { (void *)(intptr_t)id, host_read, host_output, host_event };
    const ACInput input = { size, seekable, name, format, sample_rate, channels };

    av_log_set_level(AV_LOG_QUIET);
    return ac_open(&host, &input);
}

EMSCRIPTEN_KEEPALIVE
int wasm_start(ACContext *ctx, int output, int sample_rate, int bit_rate, int encoders, int part_size, int points,
               int measure, int features, double max_seconds, int loudnorm, double i, double tp, double lra)
{
    const ACOptions options = {
        .output = output, .sample_rate = sample_rate, .bit_rate = bit_rate, .encoders = encoders,
        .part_size = part_size, .points = points, .measure = measure, .features = features,
        .max_seconds = max_seconds,
        .loudnorm = loudnorm, .loudnorm_i = i, .loudnorm_tp = tp, .loudnorm_lra = lra,
    };
    return ac_start(ctx, &options);
}

EMSCRIPTEN_KEEPALIVE
void wasm_free(uint8_t *data)
{
    av_free(data);
}
