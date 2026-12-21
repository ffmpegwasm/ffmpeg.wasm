/* Input: chunks asked of the host, and read by the demuxer */
#include <stdio.h>
#include <string.h>

#include "context.h"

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

int read_input(void *opaque, uint8_t *buf, int size)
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

int64_t seek_input(void *opaque, int64_t offset, int whence)
{
    ACContext *c = opaque;

    if (whence == AVSEEK_SIZE)
        return c->input_size >= 0 ? c->input_size : AVERROR(ENOSYS);

    /* avio_size() tries SEEK_END when the size is unknown. */
    if (whence != SEEK_SET)
        return AVERROR(EINVAL);

    /*
     * A stream can still go back to what it holds: APE's demuxer steps back a
     * few bytes before most frames, which is a seek whenever that crosses the
     * edge of the AVIOContext's buffer. The host is still asked for positions
     * in order only.
     */
    if (!c->input_seekable) {
        int held = 0;

        pthread_mutex_lock(&c->lock);
        for (int i = 0; i < 2; i++)
            if (c->slots[i].state == SLOT_READY &&
                offset >= c->slots[i].pos && offset < c->slots[i].pos + c->slots[i].size)
                held = 1;
        pthread_mutex_unlock(&c->lock);

        if (!held) {
            c->seek_refused = 1;
            return AVERROR(EPIPE);
        }
    }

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
