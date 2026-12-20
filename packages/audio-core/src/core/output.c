/* Output: chunks handed to the host */
#include <libavutil/mem.h>

#include "context.h"

/* The writer waits while the reader of a stream is this far behind. */
#define OUTPUT_LIMIT    (4 * 1024 * 1024)

int send_output(ACContext *c, int stream, const uint8_t *data, int size)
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

void ac_output_taken(ACContext *c, int stream, int size)
{
    pthread_mutex_lock(&c->lock);
    c->output_pending[stream] -= size;
    pthread_cond_broadcast(&c->changed);
    pthread_mutex_unlock(&c->lock);
}
