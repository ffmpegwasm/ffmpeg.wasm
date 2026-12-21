/*
 * The threads of one context, and what passes between them:
 *
 *   reader    demuxes, decodes and resamples the input into blocks
 *     |- segments -> encoders -> writer     AAC, in fragmented MP4, laid out
 *     |- blocks   -> writer                 PCM
 *     |- blocks   -> analyzer               waveform, loudness
 *     `- blocks   -> extractor              features
 *
 * A block is a refcounted AVFrame of BLOCK_SAMPLES planar floats, so every
 * consumer shares the same memory.
 *
 * Encoding is by far the slowest step, and one AAC encoder cannot use several
 * threads. So the audio is cut into segments which are encoded at the same
 * time. An encoder is started a few blocks early, and what it makes of those is
 * thrown away: by then its state has settled, and the segments join without a
 * seam.
 *
 * All shared state is guarded by one lock, and every wait is on one condition
 * that also wakes when the context stops. Blocks are large (a third of a
 * second), so neither is contended.
 */
#ifndef AUDIO_CORE_CONTEXT_H
#define AUDIO_CORE_CONTEXT_H

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>

#include <libavcodec/avcodec.h>
#include <libavfilter/avfilter.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/frame.h>
#include <libswresample/swresample.h>

#include "../core.h"

#define BLOCK_SAMPLES   (16 * 1024)     /* a multiple of the AAC frame size */
#define SEGMENT_BLOCKS  27              /* 10 s at 44.1 kHz */
#define SEGMENT_SAMPLES (SEGMENT_BLOCKS * BLOCK_SAMPLES)
#define LEAD_IN_BLOCKS  4               /* with less, joins.py can tell the joins */
#define QUEUE_BLOCKS    32
#define MAX_ENCODERS    8
#define MAX_SEGMENTS    (MAX_ENCODERS + 2)
#define MAX_THREADS     (MAX_ENCODERS + 4)

#define INPUT_CHUNK     (512 * 1024)
#define IO_BUFFER       (64 * 1024)

enum { SLOT_EMPTY, SLOT_PENDING, SLOT_READY };

typedef struct InputSlot {
    uint8_t *data;
    int64_t pos;
    int size;
    int state;
} InputSlot;

enum { SEGMENT_FREE, SEGMENT_READY, SEGMENT_ENCODING, SEGMENT_DONE };

typedef struct Segment {
    int state;
    int64_t seq;
    int64_t start;              /* first sample, not counting the lead-in */
    int final;                  /* the audio ends in this segment */
    /* The lead-in, the segment itself, and the block after it. */
    AVFrame *blocks[LEAD_IN_BLOCKS + SEGMENT_BLOCKS + 1];
    int nb_blocks;
    AVPacket **packets;
    int nb_packets;
    AVCodecParameters *par;
} Segment;

typedef struct BlockQueue {
    AVFrame *blocks[QUEUE_BLOCKS];
    int head, count;
    int closed;
} BlockQueue;

struct ACContext {
    ACHost host;

    pthread_mutex_t lock;
    pthread_cond_t changed;
    pthread_t threads[MAX_THREADS];
    int nb_threads;
    int running;                /* threads that have not left */
    int started;
    int finished;
    atomic_int stop;            /* an error or ac_cancel(): everyone leaves */
    int status;                 /* the first error */
    char error[128];

    /* Input */
    int64_t input_size;         /* -1 when unknown */
    int64_t input_pos;
    int input_seekable;
    const AVInputFormat *known_format;  /* once probed, or named */
    int seek_refused;           /* a stream could not go where the demuxer asked */
    char *input_name;
    char *input_format;
    int raw_rate, raw_channels;
    InputSlot slots[2];

    AVFormatContext *fmt;
    AVCodecContext *dec;
    AVStream *stream;
    char *info;

    ACOptions opt;
    int rate;                   /* of the output and the analysis */
    AVChannelLayout layout;
    const AVCodec *encoder;

    /* The reader's own state */
    SwrContext *swr;
    int swr_rate, swr_format;
    AVChannelLayout swr_layout;
    AVFrame *resampled;
    AVFrame *block;             /* being filled */
    AVFrame *lead_in[LEAD_IN_BLOCKS];   /* the last blocks, oldest first */
    Segment *segment;           /* being filled */
    int64_t nb_samples;         /* resampled so far */
    int64_t data_start;         /* where the first packet was */

    Segment segments[MAX_SEGMENTS];
    int nb_segments;
    int64_t next_segment;
    int segments_closed;
    BlockQueue pcm, analysis, extraction;
    int64_t output_pending[AC_NB_STREAMS];

    /* Progress, read without the lock */
    atomic_int read_ppm;        /* share of the input read, -1 when unknown */
    atomic_llong decoded, encoded, analyzed, extracted;
    atomic_int percent;

    float *points;
    int nb_points;
    double loudness, true_peak;
    int64_t nb_rows;
    double tempo;
    char *result;
};

/* context.c */

/* Stops the context. Only the first call counts: err, an AVERROR or 0, is why. */
void fail(ACContext *c, int status, int err);

/* input.c: the callbacks of the demuxer's AVIOContext */

int read_input(void *opaque, uint8_t *buf, int size);
int64_t seek_input(void *opaque, int64_t offset, int whence);

/* open.c */

int open_input(ACContext *c);
int duration_is_exact(const ACContext *c);
char *describe_input(const ACContext *c);

/* output.c */

/* Copies data for the host. Returns size, or less than 0. */
int send_output(ACContext *c, int stream, const uint8_t *data, int size);

/* queue.c */

int push_block(ACContext *c, BlockQueue *q, const AVFrame *block);
AVFrame *pop_block(ACContext *c, BlockQueue *q);
void clear_queue(BlockQueue *q);

/* segment.c */

void clear_segment(Segment *s);
void submit_segment(ACContext *c, int final);
int segment_block(ACContext *c, AVFrame *block);

/* graph.c */

int open_graph(ACContext *c, const char *filters, AVFilterGraph **out,
               AVFilterContext **src, AVFilterContext **sink);

/* The threads, each in the file of its name */

void run_reader(ACContext *c);
void run_encoder(ACContext *c);
void run_writer(ACContext *c);
void run_analyzer(ACContext *c);
void run_extractor(ACContext *c);

#endif
