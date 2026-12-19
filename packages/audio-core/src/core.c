/*
 * The threads of one context, and what passes between them:
 *
 *   reader    demuxes, decodes and resamples the input into blocks
 *     |- segments -> encoders -> writer     AAC, in fragmented MP4, laid out
 *     |- blocks   -> writer                 PCM
 *     |- blocks   -> analyser               waveform, loudness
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
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>

#include <libavcodec/avcodec.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavformat/avformat.h>
#include <libavutil/avassert.h>
#include <libavutil/bprint.h>
#include <libavutil/channel_layout.h>
#include <libavutil/mem.h>
#include <libavutil/opt.h>
#include <libavutil/samplefmt.h>
#include <libswresample/swresample.h>

#include "core.h"
#include "features.h"
#include "layout.h"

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
#define FRAGMENT_US     10000000
/* The writer waits while the reader of a stream is this far behind. */
#define OUTPUT_LIMIT    (4 * 1024 * 1024)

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
    int known_format;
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
    atomic_llong decoded, encoded, analysed, extracted;
    atomic_int percent;

    float *points;
    int nb_points;
    double loudness, true_peak;
    int64_t nb_rows;
    double tempo;
    char *result;
};

/* ------------------------------------------------------------------------ */
/* Stopping */

static void fail(ACContext *c, int status, int err)
{
    pthread_mutex_lock(&c->lock);
    if (!c->stop) {
        c->status = status;
        if (err)
            av_strerror(err, c->error, sizeof(c->error));
        c->stop = 1;
        pthread_cond_broadcast(&c->changed);
    }
    pthread_mutex_unlock(&c->lock);
}

static int interrupted(void *opaque)
{
    return ((ACContext *)opaque)->stop;
}

/* ------------------------------------------------------------------------ */
/* Input */

/* Takes the lock, and lets go of it while calling the host. */
static void request_input(ACContext *c, InputSlot *slot, int64_t pos)
{
    int size = INPUT_CHUNK;

    if (c->input_size >= 0)
        size = FFMIN(size, c->input_size - pos);
    slot->state = SLOT_PENDING;
    slot->pos   = pos;
    slot->size  = 0;
    pthread_mutex_unlock(&c->lock);
    c->host.read(c->host.opaque, slot - c->slots, pos, slot->data, size);
    pthread_mutex_lock(&c->lock);
}

static int read_input(void *opaque, uint8_t *buf, int size)
{
    ACContext *c = opaque;
    const int64_t pos = c->input_pos;
    InputSlot *slot, *other;
    int ret = 0;

    pthread_mutex_lock(&c->lock);
    for (;;) {
        if (c->stop) {
            ret = AVERROR_EXIT;
            goto end;
        }
        if (c->input_size >= 0 && pos >= c->input_size) {
            ret = AVERROR_EOF;
            goto end;
        }

        slot = NULL;
        for (int i = 0; i < 2; i++)
            if (c->slots[i].state != SLOT_EMPTY &&
                pos >= c->slots[i].pos && pos < c->slots[i].pos + INPUT_CHUNK)
                slot = &c->slots[i];
        if (slot && slot->state == SLOT_READY)
            break;
        if (!slot) {
            slot = c->slots[0].state != SLOT_PENDING ? &c->slots[0] : &c->slots[1];
            if (slot->state != SLOT_PENDING) {
                request_input(c, slot, pos);
                continue;       /* it may have been answered already */
            }
        }
        pthread_cond_wait(&c->changed, &c->lock);
    }

    if (slot->size < 0) {
        ret = AVERROR(EIO);
        goto end;
    }
    ret = FFMIN(size, slot->pos + slot->size - pos);
    if (ret <= 0) {
        c->input_size = slot->pos + slot->size;
        ret = AVERROR_EOF;
        goto end;
    }
    memcpy(buf, slot->data + (pos - slot->pos), ret);
    c->input_pos += ret;

    /* Fetch the next chunk while this one is being decoded, but not when the
     * demuxer only came to look at a few bytes. */
    other = &c->slots[slot == c->slots];
    if (c->input_pos - slot->pos > INPUT_CHUNK / 4 && slot->size == INPUT_CHUNK &&
        other->state != SLOT_PENDING && other->pos != slot->pos + INPUT_CHUNK &&
        (c->input_size < 0 || slot->pos + INPUT_CHUNK < c->input_size))
        request_input(c, other, slot->pos + INPUT_CHUNK);

end:
    pthread_mutex_unlock(&c->lock);
    if (ret == AVERROR(EIO))
        fail(c, AC_READ_FAILED, 0);
    return ret;
}

static int64_t seek_input(void *opaque, int64_t offset, int whence)
{
    ACContext *c = opaque;

    if (whence == AVSEEK_SIZE)
        return c->input_size >= 0 ? c->input_size : AVERROR(ENOSYS);
    if (!c->input_seekable)
        return AVERROR(EPIPE);
    return c->input_pos = offset;
}

void ac_input_ready(ACContext *c, int slot, int size)
{
    pthread_mutex_lock(&c->lock);
    c->slots[slot].size  = size;
    c->slots[slot].state = SLOT_READY;
    pthread_cond_broadcast(&c->changed);
    pthread_mutex_unlock(&c->lock);
}

/* ------------------------------------------------------------------------ */
/* Output */

static int send_output(ACContext *c, int stream, const uint8_t *data, int size)
{
    uint8_t *copy;

    if (size <= 0)
        return 0;

    pthread_mutex_lock(&c->lock);
    while (!c->stop && c->output_pending[stream] >= OUTPUT_LIMIT)
        pthread_cond_wait(&c->changed, &c->lock);
    c->output_pending[stream] += size;
    pthread_mutex_unlock(&c->lock);
    if (c->stop)
        return AVERROR_EXIT;

    copy = av_memdup(data, size);
    if (!copy)
        return AVERROR(ENOMEM);
    c->host.output(c->host.opaque, stream, copy, size);
    return size;
}

static int write_audio(void *opaque, const uint8_t *buf, int size)
{
    return send_output(opaque, AC_STREAM_AUDIO, buf, size);
}

/* The muxer's output, when it is laid out before it is sent. */
static int write_to_layout(void *opaque, const uint8_t *buf, int size)
{
    return layout_write(opaque, buf, size);
}

void ac_output_taken(ACContext *c, int stream, int size)
{
    pthread_mutex_lock(&c->lock);
    c->output_pending[stream] -= size;
    pthread_cond_broadcast(&c->changed);
    pthread_mutex_unlock(&c->lock);
}

/* ------------------------------------------------------------------------ */
/* Queues of blocks */

static int push_block(ACContext *c, BlockQueue *q, const AVFrame *block)
{
    AVFrame *ref = av_frame_clone(block);

    if (!ref)
        return AVERROR(ENOMEM);

    pthread_mutex_lock(&c->lock);
    while (!c->stop && q->count == QUEUE_BLOCKS)
        pthread_cond_wait(&c->changed, &c->lock);
    if (!c->stop) {
        q->blocks[(q->head + q->count++) % QUEUE_BLOCKS] = ref;
        ref = NULL;
        pthread_cond_broadcast(&c->changed);
    }
    pthread_mutex_unlock(&c->lock);

    av_frame_free(&ref);
    return c->stop ? AVERROR_EXIT : 0;
}

/* NULL at the end of the audio, or when the context stops. */
static AVFrame *pop_block(ACContext *c, BlockQueue *q)
{
    AVFrame *block = NULL;

    pthread_mutex_lock(&c->lock);
    while (!c->stop && !q->count && !q->closed)
        pthread_cond_wait(&c->changed, &c->lock);
    if (!c->stop && q->count) {
        block = q->blocks[q->head];
        q->blocks[q->head] = NULL;
        q->head = (q->head + 1) % QUEUE_BLOCKS;
        q->count--;
        pthread_cond_broadcast(&c->changed);
    }
    pthread_mutex_unlock(&c->lock);
    return block;
}

static void clear_queue(BlockQueue *q)
{
    for (int i = 0; i < QUEUE_BLOCKS; i++)
        av_frame_free(&q->blocks[i]);
}

/* ------------------------------------------------------------------------ */
/* Segments. Number n lives in slot n % nb_segments. */

static void clear_segment(Segment *s)
{
    for (int i = 0; i < FF_ARRAY_ELEMS(s->blocks); i++)
        av_frame_free(&s->blocks[i]);
    for (int i = 0; i < s->nb_packets; i++)
        av_packet_free(&s->packets[i]);
    av_freep(&s->packets);
    avcodec_parameters_free(&s->par);
    memset(s, 0, sizeof(*s));
}

static int add_to_segment(Segment *s, const AVFrame *block)
{
    s->blocks[s->nb_blocks] = av_frame_clone(block);
    return s->blocks[s->nb_blocks++] ? 0 : AVERROR(ENOMEM);
}

static void submit_segment(ACContext *c, int final)
{
    pthread_mutex_lock(&c->lock);
    c->segment->final = final;
    c->segment->state = SEGMENT_READY;
    c->segment = NULL;
    pthread_cond_broadcast(&c->changed);
    pthread_mutex_unlock(&c->lock);
}

static int segment_block(ACContext *c, AVFrame *block)
{
    int ret;

    if (c->segment && block->pts == c->segment->start + SEGMENT_SAMPLES) {
        if ((ret = add_to_segment(c->segment, block)) < 0)
            return ret;
        submit_segment(c, 0);
    }

    if (!c->segment) {
        Segment *s = &c->segments[c->next_segment % c->nb_segments];

        pthread_mutex_lock(&c->lock);
        while (!c->stop && s->state != SEGMENT_FREE)
            pthread_cond_wait(&c->changed, &c->lock);
        pthread_mutex_unlock(&c->lock);
        if (c->stop)
            return AVERROR_EXIT;

        s->seq   = c->next_segment++;
        s->start = block->pts;
        c->segment = s;
        for (int i = 0; i < LEAD_IN_BLOCKS; i++)
            if (c->lead_in[i] && (ret = add_to_segment(s, c->lead_in[i])) < 0)
                return ret;
    }

    av_frame_free(&c->lead_in[0]);
    memmove(&c->lead_in[0], &c->lead_in[1], (LEAD_IN_BLOCKS - 1) * sizeof(c->lead_in[0]));
    c->lead_in[LEAD_IN_BLOCKS - 1] = av_frame_clone(block);
    if (!c->lead_in[LEAD_IN_BLOCKS - 1])
        return AVERROR(ENOMEM);
    return add_to_segment(c->segment, block);
}

/* ------------------------------------------------------------------------ */
/* Encoders */

static int open_encoder(ACContext *c, AVCodecContext **out)
{
    const enum AVSampleFormat *formats;
    AVCodecContext *enc = avcodec_alloc_context3(c->encoder);
    int ret, count;

    if (!enc)
        return AVERROR(ENOMEM);
    *out = enc;

    ret = avcodec_get_supported_config(enc, NULL, AV_CODEC_CONFIG_SAMPLE_FORMAT, 0,
                                       (const void **)&formats, &count);
    if (ret < 0)
        return ret;
    enc->sample_fmt   = formats && count ? formats[0] : AV_SAMPLE_FMT_FLTP;
    enc->sample_rate  = c->rate;
    enc->time_base    = (AVRational){ 1, c->rate };
    enc->bit_rate     = c->opt.bit_rate;
    enc->flags       |= AV_CODEC_FLAG_GLOBAL_HEADER;
    enc->thread_count = 1;
    if ((ret = av_channel_layout_copy(&enc->ch_layout, &c->layout)) < 0)
        return ret;
    return avcodec_open2(enc, c->encoder, NULL);
}

/* Keeps the packets with first <= pts < end. Returns 1 once it has them all. */
static int take_packets(ACContext *c, Segment *s, AVCodecContext *enc, int64_t first, int64_t end)
{
    for (;;) {
        AVPacket *pkt = av_packet_alloc();
        int ret;

        if (!pkt)
            return AVERROR(ENOMEM);
        ret = avcodec_receive_packet(enc, pkt);
        if (ret < 0 || pkt->pts < first || pkt->pts >= end) {
            int64_t pts = pkt->pts;
            av_packet_free(&pkt);
            if (ret == AVERROR(EAGAIN))
                return 0;
            if (ret == AVERROR_EOF)
                return 1;
            if (ret < 0)
                return ret;
            if (pts >= end)
                return 1;
            continue;
        }

        c->encoded += pkt->duration;
        ret = av_dynarray_add_nofree(&s->packets, &s->nb_packets, pkt);
        if (ret < 0) {
            av_packet_free(&pkt);
            return ret;
        }
        if (pkt->pts + enc->frame_size >= end)
            return 1;
    }
}

static int encode_segment(ACContext *c, Segment *s)
{
    AVCodecContext *enc = NULL;
    SwrContext *swr = NULL;
    AVFrame *frame = NULL;
    int64_t first, end;
    int ret;

    if ((ret = open_encoder(c, &enc)) < 0)
        goto end;
    av_assert0(BLOCK_SAMPLES % enc->frame_size == 0);

    s->par = avcodec_parameters_alloc();
    frame  = av_frame_alloc();
    if (!s->par || !frame) {
        ret = AVERROR(ENOMEM);
        goto end;
    }
    if ((ret = avcodec_parameters_from_context(s->par, enc)) < 0 ||
        (ret = swr_alloc_set_opts2(&swr, &c->layout, enc->sample_fmt, c->rate,
                                   &c->layout, AV_SAMPLE_FMT_FLTP, c->rate, 0, NULL)) < 0 ||
        (ret = swr_init(swr)) < 0)
        goto end;

    /* A packet's timestamp is that of its input, less the encoder's delay. */
    first = s->seq   ? s->start - enc->initial_padding : INT64_MIN;
    end   = s->final ? INT64_MAX : s->start + SEGMENT_SAMPLES - enc->initial_padding;

    for (int b = 0; b < s->nb_blocks; b++) {
        AVFrame *block = s->blocks[b];

        for (int pos = 0; pos < block->nb_samples; pos += enc->frame_size) {
            const uint8_t *in[AV_NUM_DATA_POINTERS];

            if (c->stop) {
                ret = AVERROR_EXIT;
                goto end;
            }
            av_frame_unref(frame);
            frame->format      = enc->sample_fmt;
            frame->sample_rate = c->rate;
            frame->nb_samples  = FFMIN(enc->frame_size, block->nb_samples - pos);
            frame->pts         = block->pts + pos;
            if ((ret = av_channel_layout_copy(&frame->ch_layout, &c->layout)) < 0 ||
                (ret = av_frame_get_buffer(frame, 0)) < 0)
                goto end;
            for (int ch = 0; ch < c->layout.nb_channels; ch++)
                in[ch] = block->extended_data[ch] + pos * sizeof(float);
            if ((ret = swr_convert(swr, frame->extended_data, frame->nb_samples, in, frame->nb_samples)) < 0 ||
                (ret = avcodec_send_frame(enc, frame)) < 0 ||
                (ret = take_packets(c, s, enc, first, end)))
                goto end;
        }
        av_frame_free(&s->blocks[b]);
    }

    /* The audio ends here, or just after this segment. */
    if ((ret = avcodec_send_frame(enc, NULL)) >= 0)
        ret = take_packets(c, s, enc, first, end);

end:
    av_frame_free(&frame);
    swr_free(&swr);
    avcodec_free_context(&enc);
    for (int b = 0; b < s->nb_blocks; b++)
        av_frame_free(&s->blocks[b]);
    return FFMIN(ret, 0);
}

static void run_encoder(ACContext *c)
{
    for (;;) {
        Segment *s;
        int ret;

        pthread_mutex_lock(&c->lock);
        for (;;) {
            s = NULL;
            for (int i = 0; i < c->nb_segments; i++)
                if (c->segments[i].state == SEGMENT_READY && (!s || c->segments[i].seq < s->seq))
                    s = &c->segments[i];
            if (s || c->stop || c->segments_closed)
                break;
            pthread_cond_wait(&c->changed, &c->lock);
        }
        if (s)
            s->state = SEGMENT_ENCODING;
        pthread_mutex_unlock(&c->lock);
        if (!s || c->stop)
            return;

        ret = encode_segment(c, s);
        if (ret < 0) {
            fail(c, AC_FAILED, ret);
            return;
        }

        pthread_mutex_lock(&c->lock);
        s->state = SEGMENT_DONE;
        pthread_cond_broadcast(&c->changed);
        pthread_mutex_unlock(&c->lock);
    }
}

/* ------------------------------------------------------------------------ */
/* Writer */

static int open_muxer(ACContext *c, Layout *layout, AVFormatContext **out, const AVCodecParameters *par)
{
    AVDictionary *opts = NULL;
    AVFormatContext *mux;
    AVStream *st;
    uint8_t *buffer;
    int ret;

    if ((ret = avformat_alloc_output_context2(&mux, NULL, "mp4", NULL)) < 0)
        return ret;
    *out = mux;

    if (!(buffer = av_malloc(IO_BUFFER)))
        return AVERROR(ENOMEM);
    /* Without a seek function the muxer knows it can only go forward. */
    mux->pb = layout ? avio_alloc_context(buffer, IO_BUFFER, 1, layout, NULL, write_to_layout, NULL)
                     : avio_alloc_context(buffer, IO_BUFFER, 1, c, NULL, write_audio, NULL);
    if (!mux->pb) {
        av_free(buffer);
        return AVERROR(ENOMEM);
    }
    if (!(st = avformat_new_stream(mux, NULL)))
        return AVERROR(ENOMEM);
    st->time_base = (AVRational){ 1, c->rate };
    if ((ret = avcodec_parameters_copy(st->codecpar, par)) < 0)
        return ret;
    st->codecpar->codec_tag = 0;

    if ((ret = av_dict_set(&opts, "movflags", "cmaf", 0)) >= 0 &&
        (ret = av_dict_set_int(&opts, "frag_duration", FRAGMENT_US, 0)) >= 0)
        ret = avformat_write_header(mux, &opts);
    av_dict_free(&opts);
    return ret;
}

static int write_mp4(ACContext *c)
{
    AVFormatContext *mux = NULL;
    Layout *layout = NULL;
    int ret = 0, final = 0;

    if (c->opt.part_size > 0 && !(layout = layout_open(c->opt.part_size, write_audio, c)))
        return AVERROR(ENOMEM);

    for (int64_t seq = 0; !final; seq++) {
        Segment *s = &c->segments[seq % c->nb_segments];

        pthread_mutex_lock(&c->lock);
        while (!c->stop && s->state != SEGMENT_DONE)
            pthread_cond_wait(&c->changed, &c->lock);
        pthread_mutex_unlock(&c->lock);
        if (c->stop) {
            ret = AVERROR_EXIT;
            goto end;
        }

        if (!mux && (ret = open_muxer(c, layout, &mux, s->par)) < 0)
            goto end;
        for (int i = 0; i < s->nb_packets; i++) {
            AVPacket *pkt = s->packets[i];
            pkt->stream_index = 0;
            av_packet_rescale_ts(pkt, (AVRational){ 1, c->rate }, mux->streams[0]->time_base);
            if ((ret = av_write_frame(mux, pkt)) < 0)
                goto end;
        }
        final = s->final;

        pthread_mutex_lock(&c->lock);
        clear_segment(s);
        pthread_cond_broadcast(&c->changed);
        pthread_mutex_unlock(&c->lock);
    }
    ret = av_write_trailer(mux);
    if (ret >= 0)
        ret = mux->pb->error;
    if (ret >= 0 && layout)
        ret = layout_end(layout);

end:
    if (mux) {
        if (mux->pb)
            av_freep(&mux->pb->buffer);
        avio_context_free(&mux->pb);
        avformat_free_context(mux);
    }
    layout_free(&layout);
    return ret;
}

/* Builds "abuffer, <filters>, abuffersink" for the blocks of this context. */
static int open_graph(ACContext *c, const char *filters, AVFilterGraph **out,
                      AVFilterContext **src, AVFilterContext **sink)
{
    AVFilterInOut *inputs = avfilter_inout_alloc(), *outputs = avfilter_inout_alloc();
    AVFilterGraph *graph = avfilter_graph_alloc();
    char args[256], layout[128];
    int ret = AVERROR(ENOMEM);

    *out = graph;
    if (!graph || !inputs || !outputs)
        goto end;
    graph->nb_threads = 1;

    if ((ret = av_channel_layout_describe(&c->layout, layout, sizeof(layout))) < 0)
        goto end;
    snprintf(args, sizeof(args), "time_base=1/%d:sample_rate=%d:sample_fmt=fltp:channel_layout=%s",
             c->rate, c->rate, layout);
    if ((ret = avfilter_graph_create_filter(src, avfilter_get_by_name("abuffer"), "in", args, NULL, graph)) < 0 ||
        (ret = avfilter_graph_create_filter(sink, avfilter_get_by_name("abuffersink"), "out", NULL, NULL, graph)) < 0)
        goto end;

    /* Named as seen from the filters in between. */
    outputs->name       = av_strdup("in");
    outputs->filter_ctx = *src;
    inputs->name        = av_strdup("out");
    inputs->filter_ctx  = *sink;
    if (!outputs->name || !inputs->name) {
        ret = AVERROR(ENOMEM);
        goto end;
    }
    if ((ret = avfilter_graph_parse_ptr(graph, filters, &inputs, &outputs, NULL)) >= 0)
        ret = avfilter_graph_config(graph, NULL);

end:
    avfilter_inout_free(&inputs);
    avfilter_inout_free(&outputs);
    return ret;
}

static int write_pcm(ACContext *c)
{
    const enum AVSampleFormat format = c->opt.output == AC_OUTPUT_PCM_S16 ? AV_SAMPLE_FMT_S16 : AV_SAMPLE_FMT_FLT;
    const int sample_size = av_get_bytes_per_sample(format) * c->layout.nb_channels;
    AVFilterGraph *graph = NULL;
    AVFilterContext *src, *sink;
    AVFrame *block, *frame = av_frame_alloc();
    char filters[256] = "";
    int ret;

    if (!frame)
        return AVERROR(ENOMEM);

    if (c->opt.loudnorm)
        snprintf(filters, sizeof(filters), "loudnorm=I=%f:TP=%f:LRA=%f,aresample=%d,",
                 c->opt.loudnorm_i, c->opt.loudnorm_tp, c->opt.loudnorm_lra, c->rate);
    av_strlcatf(filters, sizeof(filters), "aformat=sample_fmts=%s", av_get_sample_fmt_name(format));
    if ((ret = open_graph(c, filters, &graph, &src, &sink)) < 0)
        goto end;

    do {
        const int nb_samples = (block = pop_block(c, &c->pcm)) ? block->nb_samples : 0;

        ret = c->stop ? AVERROR_EXIT : av_buffersrc_add_frame(src, block);
        av_frame_free(&block);
        while (ret >= 0 && (ret = av_buffersink_get_frame(sink, frame)) >= 0) {
            ret = send_output(c, AC_STREAM_AUDIO, frame->data[0], frame->nb_samples * sample_size);
            av_frame_unref(frame);
        }
        c->encoded += nb_samples;
    } while (ret == AVERROR(EAGAIN));
    if (ret == AVERROR_EOF)
        ret = 0;

end:
    av_frame_free(&frame);
    avfilter_graph_free(&graph);
    return ret;
}

static void run_writer(ACContext *c)
{
    int ret = c->opt.output == AC_OUTPUT_MP4 ? write_mp4(c) : write_pcm(c);

    if (ret < 0)
        fail(c, AC_FAILED, ret);
}

/* ------------------------------------------------------------------------ */
/* Analyser */

static AVFilterContext *find_filter(AVFilterGraph *graph, const char *name)
{
    for (unsigned i = 0; i < graph->nb_filters; i++)
        if (!strcmp(graph->filters[i]->filter->name, name))
            return graph->filters[i];
    return NULL;
}

static int read_results(ACContext *c, AVFilterGraph *graph)
{
    AVFilterContext *f;
    int ret;

    if ((f = find_filter(graph, "adumpwave"))) {
        unsigned count;

        if ((ret = av_opt_get_array_size(f->priv, "points", 0, &count)) < 0)
            return ret;
        if (!(c->points = av_calloc(count, sizeof(*c->points))))
            return AVERROR(ENOMEM);
        if ((ret = av_opt_get_array(f->priv, "points", 0, 0, count, AV_OPT_TYPE_FLOAT, c->points)) < 0)
            return ret;
        c->nb_points = count;
    }
    if ((f = find_filter(graph, "ebur128")))
        if ((ret = av_opt_get_double(f->priv, "integrated", 0, &c->loudness)) < 0 ||
            (ret = av_opt_get_double(f->priv, "true_peak",  0, &c->true_peak)) < 0)
            return ret;
    return 0;
}

static int analyse(ACContext *c)
{
    AVFilterGraph *graph = NULL;
    AVFilterContext *src, *sink;
    AVFrame *block, *frame = av_frame_alloc();
    char filters[128] = "";
    int ret;

    if (!frame)
        return AVERROR(ENOMEM);

    if (c->opt.points)
        av_strlcatf(filters, sizeof(filters), "adumpwave=w=%d", c->opt.points);
    if (c->opt.measure)
        av_strlcatf(filters, sizeof(filters), "%sebur128=peak=true:framelog=quiet", *filters ? "," : "");

    if ((ret = open_graph(c, filters, &graph, &src, &sink)) < 0)
        goto end;

    do {
        const int nb_samples = (block = pop_block(c, &c->analysis)) ? block->nb_samples : 0;

        ret = c->stop ? AVERROR_EXIT : av_buffersrc_add_frame(src, block);
        av_frame_free(&block);
        while (ret >= 0 && (ret = av_buffersink_get_frame(sink, frame)) >= 0)
            av_frame_unref(frame);
        c->analysed += nb_samples;
    } while (ret == AVERROR(EAGAIN));
    if (ret == AVERROR_EOF)
        ret = read_results(c, graph);

end:
    av_frame_free(&frame);
    avfilter_graph_free(&graph);
    return ret;
}

static void run_analyser(ACContext *c)
{
    int ret = analyse(c);

    if (ret < 0)
        fail(c, AC_FAILED, ret);
}

/* ------------------------------------------------------------------------ */
/* Extractor */

static int write_features(void *opaque, const uint8_t *data, int size)
{
    return send_output(opaque, AC_STREAM_FEATURES, data, size);
}

static void run_extractor(ACContext *c)
{
    Features *f = features_open(c->rate, write_features, c);
    AVFrame *block;
    int ret = f ? 0 : AVERROR(ENOMEM);

    while (ret >= 0 && (block = pop_block(c, &c->extraction))) {
        ret = features_add(f, (const float *const *)block->extended_data, c->layout.nb_channels, block->nb_samples);
        c->extracted += block->nb_samples;
        av_frame_free(&block);
    }
    if (ret >= 0)
        ret = c->stop ? AVERROR_EXIT : features_finish(f, &c->nb_rows, &c->tempo);
    features_close(f);
    if (ret < 0)
        fail(c, AC_FAILED, ret);
}

/* ------------------------------------------------------------------------ */
/* Reader */

static int try_decoder(ACContext *c, const AVCodec *codec, AVDictionary **opts, AVCodecContext **out)
{
    AVCodecContext *dec = avcodec_alloc_context3(codec);
    int ret = dec ? avcodec_parameters_to_context(dec, c->stream->codecpar) : AVERROR(ENOMEM);

    if (ret >= 0) {
        dec->pkt_timebase = c->stream->time_base;
        dec->thread_count = 1;
        ret = avcodec_open2(dec, codec, opts);
    }
    if (ret < 0)
        avcodec_free_context(&dec);
    *out = dec;
    return ret;
}

/*
 * For AAC there are two decoders. FFmpeg's own, the default, is several times
 * faster, but refuses some of the rarer kinds, such as ELD with SBR: those go
 * to fdk-aac. So does all xHE-AAC, as FFmpeg's lacks parts of it and may only
 * notice in the middle of a file. What fdk-aac cannot open stays with FFmpeg's.
 *
 * fdk-aac would also adjust the level and the dynamics as the file's metadata
 * asks. That is for playback: here the audio is wanted, and measured, as it is.
 */
static int open_decoder(ACContext *c, const AVCodec *codec)
{
    int ret = try_decoder(c, codec, NULL, &c->dec);

    if (codec->id == AV_CODEC_ID_AAC && (ret < 0 || c->dec->profile == AV_PROFILE_AAC_USAC)) {
        AVCodecContext *fdk;
        AVDictionary *opts = NULL;

        av_dict_set(&opts, "drc_level", "-2", 0);   /* no loudness normalization */
        av_dict_set(&opts, "drc_effect", "0", 0);   /* no compression */
        if (try_decoder(c, avcodec_find_decoder_by_name("libfdk_aac"), &opts, &fdk) >= 0) {
            avcodec_free_context(&c->dec);
            c->dec = fdk;
            ret = 0;
        }
        av_dict_free(&opts);
    }
    return ret;
}

static int open_input(ACContext *c)
{
    const AVInputFormat *format = NULL;
    const AVCodec *codec = NULL;
    AVDictionary *opts = NULL;
    uint8_t *buffer;
    int ret;

    if (c->input_format && !(format = av_find_input_format(c->input_format)))
        return AVERROR_DEMUXER_NOT_FOUND;
    if (c->raw_rate)
        av_dict_set_int(&opts, "sample_rate", c->raw_rate, 0);
    if (c->raw_channels) {
        char layout[16];
        snprintf(layout, sizeof(layout), "%dc", c->raw_channels);
        av_dict_set(&opts, "ch_layout", layout, 0);
    }

    c->fmt = avformat_alloc_context();
    buffer = av_malloc(IO_BUFFER);
    if (!c->fmt || !buffer ||
        !(c->fmt->pb = avio_alloc_context(buffer, IO_BUFFER, 0, c, read_input, NULL, seek_input))) {
        av_free(buffer);
        av_dict_free(&opts);
        return AVERROR(ENOMEM);
    }
    c->fmt->pb->seekable = c->input_seekable ? AVIO_SEEKABLE_NORMAL : 0;
    c->fmt->flags |= AVFMT_FLAG_CUSTOM_IO;
    c->fmt->interrupt_callback = (AVIOInterruptCB){ interrupted, c };

    AVIOContext *pb = c->fmt->pb;
    if (!format && (ret = av_probe_input_buffer2(pb, &format, c->input_name, c->fmt, 0, 0)) < 0) {
        av_dict_free(&opts);
        return ret;
    }
    c->known_format = 1;

    /* On failure this frees fmt, but not the custom pb. */
    ret = avformat_open_input(&c->fmt, c->input_name, format, &opts);
    av_dict_free(&opts);
    if (ret < 0) {
        av_freep(&pb->buffer);
        avio_context_free(&pb);
        return ret;
    }
    if ((ret = avformat_find_stream_info(c->fmt, NULL)) < 0)
        return ret;

    for (unsigned i = 0; i < c->fmt->nb_streams; i++) {
        AVStream *st = c->fmt->streams[i];

        if (!c->stream && st->codecpar->codec_type == AVMEDIA_TYPE_AUDIO &&
            (codec = avcodec_find_decoder(st->codecpar->codec_id)))
            c->stream = st;
        else
            st->discard = AVDISCARD_ALL;
    }
    if (!c->stream)
        return AVERROR_DECODER_NOT_FOUND;
    if (!c->stream->codecpar->sample_rate || !c->stream->codecpar->ch_layout.nb_channels)
        return AVERROR_INVALIDDATA;

    return open_decoder(c, codec);
}

/* The duration is a guess when it was worked out from the bit rate. */
static int duration_is_exact(const ACContext *c)
{
    return c->fmt->duration > 0 && c->fmt->duration_estimation_method != AVFMT_DURATION_FROM_BITRATE;
}

static char *describe_input(const ACContext *c)
{
    AVBPrint bp;
    char *out = NULL;

    av_bprint_init(&bp, 0, AV_BPRINT_SIZE_UNLIMITED);
    av_bprintf(&bp, "{\"format\":\"%s\",\"codec\":\"%s\",\"sampleRate\":%d,\"channels\":%d",
               c->fmt->iformat->name, c->dec->codec->name,
               c->dec->sample_rate, c->dec->ch_layout.nb_channels);
    if (c->fmt->duration > 0)
        av_bprintf(&bp, ",\"duration\":%f,\"durationIsExact\":%s",
                   c->fmt->duration / (double)AV_TIME_BASE, duration_is_exact(c) ? "true" : "false");
    av_bprintf(&bp, "}");
    av_bprint_finalize(&bp, &out);
    return out;
}

static int finish_block(ACContext *c)
{
    AVFrame *block = c->block;
    int ret = 0;

    c->block   = NULL;
    block->pts = c->nb_samples;
    c->nb_samples += block->nb_samples;

    if (c->opt.points || c->opt.measure)
        ret = push_block(c, &c->analysis, block);
    if (ret >= 0 && c->opt.features)
        ret = push_block(c, &c->extraction, block);
    if (ret >= 0 && c->opt.output == AC_OUTPUT_MP4)
        ret = segment_block(c, block);
    else if (ret >= 0 && c->opt.output != AC_OUTPUT_NONE)
        ret = push_block(c, &c->pcm, block);
    /* Counted last: what is decoded but not yet handed on cannot be encoded. */
    c->decoded += block->nb_samples;
    av_frame_free(&block);
    return ret;
}

static int append_samples(ACContext *c, uint8_t **data, int count)
{
    int ret;

    for (int pos = 0; pos < count;) {
        int n;

        if (!c->block) {
            AVFrame *block = c->block = av_frame_alloc();

            if (!block)
                return AVERROR(ENOMEM);
            block->format      = AV_SAMPLE_FMT_FLTP;
            block->sample_rate = c->rate;
            block->nb_samples  = BLOCK_SAMPLES;
            if ((ret = av_channel_layout_copy(&block->ch_layout, &c->layout)) < 0 ||
                (ret = av_frame_get_buffer(block, 0)) < 0)
                return ret;
            block->nb_samples = 0;
        }

        n = FFMIN(count - pos, BLOCK_SAMPLES - c->block->nb_samples);
        av_samples_copy(c->block->extended_data, data, c->block->nb_samples, pos, n,
                        c->layout.nb_channels, AV_SAMPLE_FMT_FLTP);
        c->block->nb_samples += n;
        pos += n;
        if (c->block->nb_samples == BLOCK_SAMPLES && (ret = finish_block(c)) < 0)
            return ret;
    }
    return 0;
}

/* With no frame, gets out what the resampler still holds. */
static int resample(ACContext *c, const AVFrame *frame)
{
    const int in_samples = frame ? frame->nb_samples : 0;
    int ret, size;

    if (!c->swr)
        return 0;
    size = swr_get_out_samples(c->swr, in_samples);
    if (size <= 0)
        return size;

    if (!c->resampled || c->resampled->nb_samples < size) {
        av_frame_free(&c->resampled);
        if (!(c->resampled = av_frame_alloc()))
            return AVERROR(ENOMEM);
        c->resampled->format     = AV_SAMPLE_FMT_FLTP;
        c->resampled->nb_samples = size;
        if ((ret = av_channel_layout_copy(&c->resampled->ch_layout, &c->layout)) < 0 ||
            (ret = av_frame_get_buffer(c->resampled, 0)) < 0)
            return ret;
    }
    ret = swr_convert(c->swr, c->resampled->extended_data, size,
                      frame ? (const uint8_t **)frame->extended_data : NULL, in_samples);
    return ret < 0 ? ret : append_samples(c, c->resampled->extended_data, ret);
}

static int handle_frame(ACContext *c, const AVFrame *frame)
{
    int ret;

    if (!frame->nb_samples || !frame->sample_rate || !frame->ch_layout.nb_channels)
        return 0;

    if (!c->swr || c->swr_rate != frame->sample_rate || c->swr_format != frame->format ||
        av_channel_layout_compare(&c->swr_layout, &frame->ch_layout)) {
        AVChannelLayout in = frame->ch_layout;

        if ((ret = resample(c, NULL)) < 0)
            return ret;
        swr_free(&c->swr);
        c->swr_rate   = frame->sample_rate;
        c->swr_format = frame->format;
        if ((ret = av_channel_layout_copy(&c->swr_layout, &frame->ch_layout)) < 0)
            return ret;
        if (in.order == AV_CHANNEL_ORDER_UNSPEC)
            av_channel_layout_default(&in, in.nb_channels);
        if ((ret = swr_alloc_set_opts2(&c->swr, &c->layout, AV_SAMPLE_FMT_FLTP, c->rate,
                                       &in, frame->format, frame->sample_rate, 0, NULL)) < 0 ||
            (ret = swr_init(c->swr)) < 0)
            return ret;
    }
    if ((ret = resample(c, frame)) < 0)
        return ret;
    if (c->opt.max_seconds > 0 && c->nb_samples > c->opt.max_seconds * c->rate) {
        fail(c, AC_TOO_LONG, 0);
        return AVERROR_EXIT;
    }
    return 0;
}

/* Damaged packets are skipped. With no packet, drains the decoder. */
static int decode(ACContext *c, const AVPacket *pkt, AVFrame *frame)
{
    int ret = avcodec_send_packet(c->dec, pkt);

    if (ret == AVERROR(ENOMEM))
        return ret;
    for (;;) {
        ret = avcodec_receive_frame(c->dec, frame);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF)
            return 0;
        if (ret == AVERROR(ENOMEM))
            return ret;
        if (ret < 0) {
            if (pkt)
                return 0;
            continue;
        }
        ret = handle_frame(c, frame);
        av_frame_unref(frame);
        if (ret < 0)
            return ret;
    }
}

static void update_read(ACContext *c, const AVPacket *pkt)
{
    double part = -1;

    if (duration_is_exact(c)) {
        const int64_t start = c->stream->start_time == AV_NOPTS_VALUE ? 0 : c->stream->start_time;
        const int64_t pts   = pkt->pts == AV_NOPTS_VALUE ? pkt->dts : pkt->pts;
        if (pts == AV_NOPTS_VALUE)
            return;
        part = (pts - start) * av_q2d(c->stream->time_base) / (c->fmt->duration / (double)AV_TIME_BASE);
    } else if (c->input_size > 0) {
        const int64_t pos = pkt->pos >= 0 ? pkt->pos : avio_tell(c->fmt->pb);
        if (c->data_start < 0)
            c->data_start = pos;
        if (c->input_size > c->data_start)
            part = (pos - c->data_start) / (double)(c->input_size - c->data_start);
    }
    if (part >= 0)
        c->read_ppm = FFMAX(c->read_ppm, (int)(FFMIN(part, 1) * 1000000));
}

/*
 * Why nothing could be read. Demuxers do not say when the reason was that they
 * could not seek, so for a stream of a known format that is the assumption.
 */
static int unreadable(const ACContext *c)
{
    return c->known_format && !c->input_seekable ? AC_NEEDS_SEEK : AC_UNSUPPORTED;
}

static int read_all(ACContext *c)
{
    AVPacket *pkt = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    int ret = AVERROR(ENOMEM);

    if (!pkt || !frame)
        goto end;

    while ((ret = av_read_frame(c->fmt, pkt)) >= 0 || ret == AVERROR(EAGAIN)) {
        if (ret >= 0 && pkt->stream_index == c->stream->index) {
            update_read(c, pkt);
            ret = decode(c, pkt, frame);
        }
        av_packet_unref(pkt);
        if (c->stop)
            ret = AVERROR_EXIT;
        if (ret < 0 && ret != AVERROR(EAGAIN))
            goto end;
    }
    /* A file that breaks off is used up to that point. */
    if (c->stop) {
        ret = AVERROR_EXIT;
        goto end;
    }

    if ((ret = decode(c, NULL, frame)) < 0 || (ret = resample(c, NULL)) < 0)
        goto end;
    if (c->block && c->block->nb_samples && (ret = finish_block(c)) < 0)
        goto end;
    c->read_ppm = 1000000;

    if (!c->nb_samples) {
        fail(c, unreadable(c), 0);
        ret = AVERROR_EXIT;
        goto end;
    }
    if (c->segment)
        submit_segment(c, 1);

    pthread_mutex_lock(&c->lock);
    c->segments_closed = c->pcm.closed = c->analysis.closed = c->extraction.closed = 1;
    pthread_cond_broadcast(&c->changed);
    pthread_mutex_unlock(&c->lock);

end:
    av_packet_free(&pkt);
    av_frame_free(&frame);
    return ret;
}

static void run_reader(ACContext *c)
{
    int ret = open_input(c);

    if (ret >= 0 && !(c->info = describe_input(c)))
        ret = AVERROR(ENOMEM);
    if (ret < 0) {
        fail(c, ret == AVERROR(ENOMEM) ? AC_FAILED : unreadable(c), ret);
    } else {
        c->host.event(c->host.opaque, AC_EVENT_OPENED);

        pthread_mutex_lock(&c->lock);
        while (!c->stop && !c->started)
            pthread_cond_wait(&c->changed, &c->lock);
        pthread_mutex_unlock(&c->lock);

        if (!c->stop && (ret = read_all(c)) < 0)
            fail(c, AC_FAILED, ret);
    }

    /* The host may still be writing to these. */
    pthread_mutex_lock(&c->lock);
    while (c->slots[0].state == SLOT_PENDING || c->slots[1].state == SLOT_PENDING)
        pthread_cond_wait(&c->changed, &c->lock);
    pthread_mutex_unlock(&c->lock);
}

/* ------------------------------------------------------------------------ */
/* Life of a context */

static void print_number(AVBPrint *bp, const char *name, double value)
{
    if (isfinite(value))
        av_bprintf(bp, ",\"%s\":%f", name, value);
    else
        av_bprintf(bp, ",\"%s\":null", name);
}

static char *describe_result(const ACContext *c)
{
    AVBPrint bp;
    char *out = NULL;

    av_bprint_init(&bp, 0, AV_BPRINT_SIZE_UNLIMITED);
    av_bprintf(&bp, "{\"status\":%d", c->status);
    if (c->status) {
        av_bprintf(&bp, ",\"error\":\"%s\"", c->error);
    } else {
        av_bprintf(&bp, ",\"sampleRate\":%d,\"channels\":%d", c->rate, c->layout.nb_channels);
        print_number(&bp, "duration", c->nb_samples / (double)c->rate);
        if (c->opt.measure) {
            print_number(&bp, "loudness", c->loudness);
            print_number(&bp, "truePeak", c->true_peak);
        }
        if (c->opt.features)
            av_bprintf(&bp, ",\"features\":{\"version\":%d,\"rows\":%"PRId64",\"columns\":%d},\"tempo\":%f",
                       FEATURES_VERSION, c->nb_rows, FEATURES_COLUMNS, c->tempo);
    }
    av_bprintf(&bp, "}");
    av_bprint_finalize(&bp, &out);
    return out;
}

static void leave(ACContext *c)
{
    int last;

    pthread_mutex_lock(&c->lock);
    last = !--c->running;
    if (last) {
        c->finished = 1;
        c->result   = describe_result(c);
    }
    pthread_mutex_unlock(&c->lock);
    if (last)
        c->host.event(c->host.opaque, AC_EVENT_FINISHED);
}

#define THREAD(name)                    \
    static void *name##_thread(void *c) \
    {                                   \
        run_##name(c);                  \
        leave(c);                       \
        return NULL;                    \
    }
THREAD(reader)
THREAD(encoder)
THREAD(writer)
THREAD(analyser)
THREAD(extractor)

/* Settles the rate and layout, before the threads that need them are started. */
static int pick_output(ACContext *c)
{
    AVChannelLayout in = c->dec->ch_layout;
    const AVChannelLayout *layouts;
    const int *rates;
    int ret, count;

    c->rate = c->opt.sample_rate ? c->opt.sample_rate : c->dec->sample_rate;
    if (in.order == AV_CHANNEL_ORDER_UNSPEC)
        av_channel_layout_default(&in, in.nb_channels);
    if (in.nb_channels > AV_NUM_DATA_POINTERS)
        in = (AVChannelLayout)AV_CHANNEL_LAYOUT_STEREO;

    if (c->opt.output == AC_OUTPUT_MP4) {
        if (!(c->encoder = avcodec_find_encoder_by_name("libfdk_aac")))
            return AVERROR_ENCODER_NOT_FOUND;
        if ((ret = avcodec_get_supported_config(NULL, c->encoder, AV_CODEC_CONFIG_CHANNEL_LAYOUT, 0,
                                                (const void **)&layouts, &count)) < 0)
            return ret;
        if (layouts) {
            int i;
            for (i = 0; i < count && av_channel_layout_compare(&layouts[i], &in); i++);
            if (i == count)
                in = in.nb_channels == 1 ? (AVChannelLayout)AV_CHANNEL_LAYOUT_MONO
                                         : (AVChannelLayout)AV_CHANNEL_LAYOUT_STEREO;
        }

        /* The same rate, or else the next one up. */
        if ((ret = avcodec_get_supported_config(NULL, c->encoder, AV_CODEC_CONFIG_SAMPLE_RATE, 0,
                                                (const void **)&rates, &count)) < 0)
            return ret;
        if (rates) {
            int best = 0, max = 0;
            for (int i = 0; i < count; i++) {
                max = FFMAX(max, rates[i]);
                if (rates[i] >= c->rate && (!best || rates[i] < best))
                    best = rates[i];
            }
            c->rate = best ? best : max;
        }
    }
    return av_channel_layout_copy(&c->layout, &in);
}

/* With the lock held, so that no thread can leave before all are counted. */
static int start_thread(ACContext *c, void *(*run)(void *))
{
    int err = pthread_create(&c->threads[c->nb_threads], NULL, run, c);

    if (err)
        return AVERROR(err);
    c->nb_threads++;
    c->running++;
    return 0;
}

ACContext *ac_open(const ACHost *host, const ACInput *input)
{
    ACContext *c = av_mallocz(sizeof(*c));
    int ret;

    if (!c)
        return NULL;
    pthread_mutex_init(&c->lock, NULL);
    pthread_cond_init(&c->changed, NULL);
    c->host           = *host;
    c->input_size     = input->size;
    c->input_seekable = input->seekable;
    c->raw_rate       = input->sample_rate;
    c->raw_channels   = input->channels;
    c->data_start     = -1;
    c->read_ppm       = -1;
    c->slots[0].data  = av_malloc(INPUT_CHUNK);
    c->slots[1].data  = av_malloc(INPUT_CHUNK);
    c->input_name     = av_strdup(input->name);
    c->input_format   = av_strdup(input->format);
    if (!c->slots[0].data || !c->slots[1].data ||
        (input->name && !c->input_name) || (input->format && !c->input_format)) {
        ac_close(c);
        return NULL;
    }

    pthread_mutex_lock(&c->lock);
    ret = start_thread(c, reader_thread);
    pthread_mutex_unlock(&c->lock);
    if (ret < 0) {
        ac_close(c);
        return NULL;
    }
    return c;
}

int ac_start(ACContext *c, const ACOptions *options)
{
    int ret;

    pthread_mutex_lock(&c->lock);
    if (c->stop || c->started || !c->info) {
        pthread_mutex_unlock(&c->lock);
        return AC_CANCELLED;
    }

    c->opt = *options;
    ret = pick_output(c);
    if (c->opt.output == AC_OUTPUT_MP4) {
        const int encoders = av_clip(c->opt.encoders, 1, MAX_ENCODERS);

        c->nb_segments = encoders + 2;
        for (int i = 0; i < encoders && ret >= 0; i++)
            ret = start_thread(c, encoder_thread);
    }
    if (c->opt.output != AC_OUTPUT_NONE && ret >= 0)
        ret = start_thread(c, writer_thread);
    if ((c->opt.points || c->opt.measure) && ret >= 0)
        ret = start_thread(c, analyser_thread);
    if (c->opt.features && ret >= 0)
        ret = start_thread(c, extractor_thread);

    c->started = 1;
    pthread_cond_broadcast(&c->changed);
    pthread_mutex_unlock(&c->lock);

    /* Whatever did start leaves again, and AC_EVENT_FINISHED follows. */
    if (ret < 0)
        fail(c, AC_FAILED, ret);
    return AC_OK;
}

void ac_cancel(ACContext *c)
{
    fail(c, AC_CANCELLED, 0);
}

void ac_close(ACContext *c)
{
    if (!c)
        return;
    for (int i = 0; i < c->nb_threads; i++)
        pthread_join(c->threads[i], NULL);

    for (int i = 0; i < MAX_SEGMENTS; i++)
        clear_segment(&c->segments[i]);
    clear_queue(&c->pcm);
    clear_queue(&c->analysis);
    clear_queue(&c->extraction);
    av_frame_free(&c->block);
    for (int i = 0; i < LEAD_IN_BLOCKS; i++)
        av_frame_free(&c->lead_in[i]);
    av_frame_free(&c->resampled);
    swr_free(&c->swr);
    av_channel_layout_uninit(&c->swr_layout);
    av_channel_layout_uninit(&c->layout);
    avcodec_free_context(&c->dec);
    if (c->fmt) {
        AVIOContext *pb = c->fmt->pb;
        avformat_close_input(&c->fmt);
        av_freep(&pb->buffer);
        avio_context_free(&pb);
    }
    av_freep(&c->slots[0].data);
    av_freep(&c->slots[1].data);
    av_freep(&c->input_name);
    av_freep(&c->input_format);
    av_freep(&c->points);
    av_freep(&c->info);
    av_freep(&c->result);
    pthread_cond_destroy(&c->changed);
    pthread_mutex_destroy(&c->lock);
    av_free(c);
}

int ac_progress(ACContext *c)
{
    const int read_ppm = c->read_ppm;
    const long long decoded = c->decoded;
    long long done = decoded;
    int percent;

    if (read_ppm < 0)
        return -1;
    if (c->opt.output != AC_OUTPUT_NONE)
        done = FFMIN(done, c->encoded);
    if (c->opt.points || c->opt.measure)
        done = FFMIN(done, c->analysed);
    if (c->opt.features)
        done = FFMIN(done, c->extracted);
    percent = decoded > 0 ? read_ppm / 10000.0 * done / decoded : 0;
    c->percent = av_clip(percent, c->percent, 99);
    return c->percent;
}

const char *ac_info(ACContext *c)   { return c->info; }
const char *ac_result(ACContext *c) { return c->result; }

const float *ac_points(ACContext *c, int *count)
{
    *count = c->nb_points;
    return c->points;
}
