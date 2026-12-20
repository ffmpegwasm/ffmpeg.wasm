/*
 * Boxes are collected whole. The head is passed on at once. A fragment is held
 * until the next one has come, because only then is it known whether it is the
 * last of its part, and has to fill what is left of it.
 */
#include <string.h>

#include <libavutil/error.h>
#include <libavutil/intreadwrite.h>
#include <libavutil/macros.h>
#include <libavutil/mem.h>

#include "layout.h"

/* What encrypting adds: `sinf` to the head, `saiz`, `saio` and `senc` to every
 * `traf`. The server that does it expects exactly these. */
#define HEAD_GAP     97
#define FRAGMENT_GAP 53

#define BOX_HEADER   8
#define MAX_BOX      (64 * 1024 * 1024)

typedef struct Buffer {
    uint8_t *data;
    unsigned capacity;
    int size;
} Buffer;

struct Layout {
    LayoutWrite write;
    void *opaque;
    int part_size;
    int room;           /* left in the part, after the fragment that is held */
    Buffer held;        /* a moof and its mdat, as the muxer wrote them */
    Buffer next;        /* the box being collected, after its moof if an mdat */
    int box;            /* where in next that box starts */
};

static int append(Buffer *b, const uint8_t *data, int size)
{
    uint8_t *grown = av_fast_realloc(b->data, &b->capacity, b->size + size);

    if (!grown)
        return AVERROR(ENOMEM);

    b->data = grown;
    memcpy(b->data + b->size, data, size);
    b->size += size;

    return 0;
}

/* A box of the given type between two positions, or -1. */
static int find_box(const uint8_t *data, int pos, int end, uint32_t type)
{
    while (end - pos >= BOX_HEADER) {
        const uint32_t size = AV_RB32(data + pos);

        if (size < BOX_HEADER || size > end - pos)
            return -1;
        if (AV_RB32(data + pos + 4) == type)
            return pos;
        pos += size;
    }
    return -1;
}

static void put_free(uint8_t *data, int size)
{
    AV_WB32(data, size);
    AV_WB32(data + 4, MKBETAG('f','r','e','e'));
}

static void grow(uint8_t *data, int by)
{
    AV_WB32(data, AV_RB32(data) + by);
}

/* Writes the fragment that is held, if any, with its gap and so much padding. */
static int write_held(Layout *l, int padding)
{
    const uint8_t *in = l->held.data;
    const int size = l->held.size, added = FRAGMENT_GAP + padding;
    int traf, traf_end, trun, ret;

    uint8_t *out;

    if (!size)
        return 0;

    if ((traf = find_box(in, BOX_HEADER, AV_RB32(in), MKBETAG('t','r','a','f'))) < 0)
        return AVERROR_INVALIDDATA;

    traf_end = traf + AV_RB32(in + traf);
    trun = find_box(in, traf + BOX_HEADER, traf_end, MKBETAG('t','r','u','n'));

    /* Its flags have to say that it gives the offset of the samples. */
    if (trun < 0 || AV_RB32(in + trun) < 20 || !(in[trun + 11] & 1))
        return AVERROR_INVALIDDATA;

    if (!(out = av_mallocz(size + added)))
        return AVERROR(ENOMEM);

    memcpy(out, in, traf_end);
    memcpy(out + traf_end + added, in + traf_end, size - traf_end);
    put_free(out + traf_end, FRAGMENT_GAP);

    if (padding)
        put_free(out + traf_end + FRAGMENT_GAP, padding);

    grow(out, added);
    grow(out + traf, added);
    grow(out + trun + 16, added);

    ret = l->write(l->opaque, out, size + added);

    av_free(out);
    l->held.size = 0;

    return ret;
}

/* What is left has to be nothing, or enough for a box. */
static int fits(int size, int room)
{
    return size == room || size <= room - BOX_HEADER;
}

static int take_fragment(Layout *l)
{
    const int size = l->next.size + FRAGMENT_GAP;
    int padding = 0, ret;

    if (!fits(size, l->room)) {
        if (!l->held.size || !fits(size, l->part_size))
            return AVERROR(ERANGE);

        padding = l->room;
        l->room = l->part_size;
    }

    if ((ret = write_held(l, padding)) < 0)
        return ret;

    l->room -= size;
    FFSWAP(Buffer, l->held, l->next);

    return 0;
}

static int take_head(Layout *l, uint32_t type)
{
    uint8_t gap[HEAD_GAP] = { 0 };
    int ret;

    put_free(gap, HEAD_GAP);

    if (type == MKBETAG('m','o','o','v') && (ret = append(&l->next, gap, HEAD_GAP)) < 0)
        return ret;

    l->room -= l->next.size;

    return l->write(l->opaque, l->next.data, l->next.size);
}

/* The box in next is whole. */
static int take_box(Layout *l)
{
    const uint32_t type = AV_RB32(l->next.data + l->box + 4);
    int ret = 0;

    /* An mdat comes after a moof, and nothing else does. */
    if ((type == MKBETAG('m','d','a','t')) != (l->box > 0))
        return AVERROR_INVALIDDATA;

    switch (type) {
        case MKBETAG('f','t','y','p'):
        case MKBETAG('m','o','o','v'):
            ret = take_head(l, type);
            break;

        case MKBETAG('m','o','o','f'):
            l->box = l->next.size;
            return 0;

        case MKBETAG('m','d','a','t'):
            ret = take_fragment(l);
            break;

        case MKBETAG('m','f','r','a'):
            break;          /* its offsets are no longer true, and nobody reads it */

        default:
            return AVERROR_INVALIDDATA;
    }

    l->next.size = l->box = 0;

    return ret;
}

Layout *layout_open(int part_size, LayoutWrite write, void *opaque)
{
    Layout *l = av_mallocz(sizeof(*l));

    if (!l)
        return NULL;

    l->write     = write;
    l->opaque    = opaque;
    l->part_size = l->room = part_size;

    return l;
}

int layout_write(Layout *l, const uint8_t *data, int size)
{
    while (size > 0) {
        /* The header first, and then as much as it says. */
        int have = l->next.size - l->box, ret;
        const int want = have < BOX_HEADER ? BOX_HEADER : AV_RB32(l->next.data + l->box);
        const int part = FFMIN(size, want - have);

        if ((ret = append(&l->next, data, part)) < 0)
            return ret;

        data += part;
        size -= part;
        have += part;

        if (have >= BOX_HEADER) {
            const uint32_t box_size = AV_RB32(l->next.data + l->box);

            if (box_size < BOX_HEADER || box_size > MAX_BOX)
                return AVERROR_INVALIDDATA;

            if (have == box_size && (ret = take_box(l)) < 0)
                return ret;
        }
    }
    return 0;
}

int layout_end(Layout *l)
{
    return l->next.size ? AVERROR_INVALIDDATA : write_held(l, 0);
}

void layout_free(Layout **l)
{
    if (!*l)
        return;

    av_free((*l)->held.data);
    av_free((*l)->next.data);
    av_freep(l);
}
