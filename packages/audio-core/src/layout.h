/*
 * Lays a fragmented MP4 out so that it can be encrypted in place later, and one
 * part at a time: CENC's `cbcs` adds boxes to the head and to every fragment,
 * and this leaves `free` boxes of their size where they go. No fragment crosses
 * from one part into the next. The samples are not touched.
 *
 *   ftyp moov free | moof(traf(... free)) mdat | ... | moof(traf(... free free)) mdat
 *                                                      the last one of a part ^
 */
#ifndef AUDIO_CORE_LAYOUT_H
#define AUDIO_CORE_LAYOUT_H

#include <stdint.h>

typedef struct Layout Layout;

/* Takes the file's next bytes. Less than 0 is an AVERROR, and ends it. */
typedef int (*LayoutWrite)(void *opaque, const uint8_t *data, int size);

/* NULL when out of memory. */
Layout *layout_open(int part_size, LayoutWrite write, void *opaque);

/*
 * The muxer's next bytes, in pieces of any size. Fails with AVERROR(ERANGE)
 * when a fragment does not fit a part.
 */
int layout_write(Layout *l, const uint8_t *data, int size);

/* The muxer is done: writes what was held back. */
int layout_end(Layout *l);

void layout_free(Layout **l);

#endif
