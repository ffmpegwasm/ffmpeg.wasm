/* The life of a context: opening, starting, stopping, progress and results */
#include <math.h>

#include <libavutil/bprint.h>
#include <libavutil/mem.h>

#include "context.h"
#include "../features.h"

void fail(ACContext *c, int status, int err)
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

    if (c->status)
        av_bprintf(&bp, ",\"error\":\"%s\"", c->error);
    else {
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
THREAD(analyzer)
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

        if (
            (ret = avcodec_get_supported_config(NULL, c->encoder, AV_CODEC_CONFIG_CHANNEL_LAYOUT, 0,
                                                (const void **)&layouts, &count)) < 0
        ) return ret;

        if (layouts) {
            int i;
            for (i = 0; i < count && av_channel_layout_compare(&layouts[i], &in); i++);

            if (i == count)
                in = in.nb_channels == 1 ? (AVChannelLayout)AV_CHANNEL_LAYOUT_MONO
                                         : (AVChannelLayout)AV_CHANNEL_LAYOUT_STEREO;
        }

        /* The same rate, or else the next one up. */
        if ((ret = avcodec_get_supported_config(NULL, c->encoder, AV_CODEC_CONFIG_SAMPLE_RATE, 0,
                                                (const void **)&rates, &count)) < 0
        ) return ret;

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

    if (
        !c->slots[0].data ||
        !c->slots[1].data ||
        (input->name && !c->input_name) ||
        (input->format && !c->input_format)
    ) {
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
        ret = start_thread(c, analyzer_thread);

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
        done = FFMIN(done, c->analyzed);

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
