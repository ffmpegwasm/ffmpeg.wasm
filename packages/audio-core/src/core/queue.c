/* Queues of blocks */
#include "context.h"

int push_block(ACContext *c, BlockQueue *q, const AVFrame *block)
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
AVFrame *pop_block(ACContext *c, BlockQueue *q)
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

void clear_queue(BlockQueue *q)
{
    for (int i = 0; i < QUEUE_BLOCKS; i++)
        av_frame_free(&q->blocks[i]);
}
