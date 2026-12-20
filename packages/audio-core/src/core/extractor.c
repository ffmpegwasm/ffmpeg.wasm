/* Extractor: features */
#include "context.h"
#include "../features.h"

static int write_features(void *opaque, const uint8_t *data, int size)
{
    return send_output(opaque, AC_STREAM_FEATURES, data, size);
}

void run_extractor(ACContext *c)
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
