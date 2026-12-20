/* Segments. Number n lives in slot n % nb_segments. */
#include <string.h>

#include <libavutil/mem.h>

#include "context.h"

void clear_segment(Segment *s)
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

void submit_segment(ACContext *c, int final)
{
    pthread_mutex_lock(&c->lock);
    c->segment->final = final;
    c->segment->state = SEGMENT_READY;
    c->segment = NULL;
    pthread_cond_broadcast(&c->changed);
    pthread_mutex_unlock(&c->lock);
}

int segment_block(ACContext *c, AVFrame *block)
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
