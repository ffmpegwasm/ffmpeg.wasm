/* Writer: MP4 out of the encoded segments, or PCM out of the blocks */
#include <stdio.h>

#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavutil/avstring.h>
#include <libavutil/mem.h>
#include <libavutil/samplefmt.h>

#include "context.h"
#include "../layout.h"

#define FRAGMENT_US     10000000

static int write_audio(void *opaque, const uint8_t *buf, int size)
{
    return send_output(opaque, AC_STREAM_AUDIO, buf, size);
}

/* The muxer's output, when it is laid out before it is sent. */
static int write_to_layout(void *opaque, const uint8_t *buf, int size)
{
    return layout_write(opaque, buf, size);
}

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

    if (
        (ret = av_dict_set(&opts, "movflags", "cmaf", 0)) >= 0 &&
        (ret = av_dict_set_int(&opts, "frag_duration", FRAGMENT_US, 0)) >= 0
    )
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

void run_writer(ACContext *c)
{
    int ret = c->opt.output == AC_OUTPUT_MP4 ? write_mp4(c) : write_pcm(c);

    if (ret < 0)
        fail(c, AC_FAILED, ret);
}
