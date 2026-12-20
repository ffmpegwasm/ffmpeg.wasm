/* Encoders: each turns one segment at a time into AAC packets */
#include <libavutil/avassert.h>
#include <libavutil/mem.h>

#include "context.h"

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

void run_encoder(ACContext *c)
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
