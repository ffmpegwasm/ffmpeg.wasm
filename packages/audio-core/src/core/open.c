/* Opening the input: its format, the audio stream and a decoder */
#include <stdio.h>

#include <libavutil/bprint.h>
#include <libavutil/mem.h>

#include "context.h"

static int interrupted(void *opaque)
{
    return ((ACContext *)opaque)->stop;
}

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

int open_input(ACContext *c)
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

    c->known_format = format;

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
int duration_is_exact(const ACContext *c)
{
    return c->fmt->duration > 0 && c->fmt->duration_estimation_method != AVFMT_DURATION_FROM_BITRATE;
}

char *describe_input(const ACContext *c)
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
