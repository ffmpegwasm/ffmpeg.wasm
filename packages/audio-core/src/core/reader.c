/* Reader: demuxes, decodes and resamples the input into blocks */
#include <string.h>

#include <libavutil/samplefmt.h>

#include "context.h"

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

    if (
        !c->swr ||
        c->swr_rate != frame->sample_rate ||
        c->swr_format != frame->format ||
        av_channel_layout_compare(&c->swr_layout, &frame->ch_layout)
    ) {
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
 * Why nothing could be read: err is what opening failed with, or 0 when it
 * worked and no audio came. A stream may have needed to seek. Most demuxers try,
 * and are refused: MP4 with its index after the audio. These give up without
 * trying, when what they need comes later in the file: WavPack with more than
 * two channels or DSD, AIFF with the sound before its format, WAV with the data
 * before it, and CAF with its packet table after the data.
 */
static int unreadable(const ACContext *c, int err)
{
    static const char *const give_up[] = { "aiff", "caf", "w64", "wav", "wv" };

    if (c->input_seekable || !c->known_format || err == AVERROR_DECODER_NOT_FOUND)
        return AC_UNSUPPORTED;
    if (c->seek_refused)
        return AC_NEEDS_SEEK;
    for (int i = 0; i < FF_ARRAY_ELEMS(give_up); i++)
        if (!strcmp(c->known_format->name, give_up[i]))
            return AC_NEEDS_SEEK;
    return AC_UNSUPPORTED;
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
        fail(c, unreadable(c, 0), 0);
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

void run_reader(ACContext *c)
{
    int ret = open_input(c);

    if (ret >= 0 && !(c->info = describe_input(c)))
        ret = AVERROR(ENOMEM);

    if (ret < 0) {
        fail(c, ret == AVERROR(ENOMEM) ? AC_FAILED : unreadable(c, ret), ret);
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
