/*
 * audio-core: decodes audio of almost any format and, in one pass, encodes it
 * to fragmented MP4 (or PCM), reduces it to a waveform, measures it and
 * extracts features.
 *
 * All work happens on threads the core starts. It talks to its host through
 * ACHost: the host never blocks, and answers requests whenever it can. In the
 * browser the host is a worker's event loop (wasm.c); in tests, a thread.
 *
 * The life of a context:
 *
 *   ac_open()   -> AC_EVENT_OPENED: ac_info() is ready
 *   ac_start()  -> output chunks -> AC_EVENT_FINISHED: ac_result() is ready
 *   ac_close()
 *
 * AC_EVENT_FINISHED comes exactly once, also when opening failed or the job
 * was cancelled, and is the last thing the host hears. Only then may the
 * context be closed.
 */
#ifndef AUDIO_CORE_H
#define AUDIO_CORE_H

#include <stdint.h>

typedef struct ACContext ACContext;

enum {
    AC_EVENT_OPENED = 1,
    AC_EVENT_FINISHED,
};

enum {
    AC_OK = 0,
    AC_CANCELLED   = -1,
    AC_UNSUPPORTED = -2,    /* not audio, or a format this build cannot decode */
    AC_NEEDS_SEEK  = -3,    /* a stream that cannot be read front to back */
    AC_TOO_LONG    = -4,    /* longer than max_seconds */
    AC_READ_FAILED = -5,    /* the host could not deliver the input */
    AC_FAILED      = -6,
};

enum {
    AC_OUTPUT_NONE,
    AC_OUTPUT_MP4,
    AC_OUTPUT_PCM_S16,
    AC_OUTPUT_PCM_F32,
};

enum {
    AC_STREAM_AUDIO,
    AC_STREAM_FEATURES,
    AC_NB_STREAMS,
};

/* Called from the core's threads. None of these may block. */
typedef struct ACHost {
    void *opaque;
    /*
     * Fill data with size bytes from position pos, then call
     * ac_input_ready(). Every request must be answered, also after
     * ac_cancel(). Two can be open at a time.
     */
    void (*read)(void *opaque, int slot, int64_t pos, uint8_t *data, int size);
    /* A chunk of output. The host frees data with av_free(), and calls
     * ac_output_taken() once the reader has consumed it. */
    void (*output)(void *opaque, int stream, uint8_t *data, int size);
    void (*event)(void *opaque, int event);
} ACHost;

typedef struct ACInput {
    int64_t size;           /* in bytes, -1 when unknown */
    int seekable;           /* 0: positions are asked for in order only */
    const char *name;       /* NULL or the file's name: some formats are only
                             * told apart by their extension */
    /* For headerless input only, else NULL and 0. */
    const char *format;     /* an FFmpeg demuxer name, such as "s16le" */
    int sample_rate;
    int channels;
} ACInput;

typedef struct ACOptions {
    int output;
    int sample_rate;        /* 0 keeps the input's */
    int bit_rate;           /* AAC, in bits per second */
    int encoders;           /* AAC encoder threads */
    int part_size;          /* MP4 only: laid out for encryption in parts of
                             * so many bytes, see layout.h. 0 for neither */
    int points;             /* waveform points, 0 for no waveform */
    int measure;            /* integrated loudness and true peak */
    int features;           /* on AC_STREAM_FEATURES, see features.h */
    double max_seconds;     /* 0 for no limit */
    /* PCM output only: normalize the loudness. */
    int loudnorm;
    double loudnorm_i, loudnorm_tp, loudnorm_lra;
} ACOptions;

ACContext *ac_open(const ACHost *host, const ACInput *input);
int  ac_start(ACContext *ctx, const ACOptions *options);
/* Stops at the next opportunity. AC_EVENT_FINISHED still follows. */
void ac_cancel(ACContext *ctx);
void ac_close(ACContext *ctx);

/* Answers ACHost.read: the number of bytes filled in. Fewer than asked for
 * means the input ends there, less than 0 that reading failed. */
void ac_input_ready(ACContext *ctx, int slot, int size);
void ac_output_taken(ACContext *ctx, int stream, int size);

/* 0-99 while running, or -1 when it cannot be known. Never decreases. */
int ac_progress(ACContext *ctx);

/* JSON, valid until ac_close(). */
const char *ac_info(ACContext *ctx);
const char *ac_result(ACContext *ctx);
const float *ac_points(ACContext *ctx, int *count);

#endif
