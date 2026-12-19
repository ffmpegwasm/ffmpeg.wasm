/*
 * Lays a file out, for layout.py:
 *
 *   layout <part size> <piece size> <input> <output>
 *
 * The piece size is how many bytes layout_write() is given at a time, 0 for all
 * at once. The exit status is 0, 1 when the layout failed, or 2 for anything
 * else.
 */
#include <stdio.h>
#include <stdlib.h>

#include <libavutil/error.h>

#include "../src/layout.h"

static int write_file(void *opaque, const uint8_t *data, int size)
{
    return fwrite(data, 1, size, opaque) == size ? 0 : AVERROR(EIO);
}

int main(int argc, char **argv)
{
    FILE *in, *out;
    Layout *l;
    uint8_t *data;
    long size;
    int piece, ret = 0;

    if (argc != 5 || !(in = fopen(argv[3], "rb")) || !(out = fopen(argv[4], "wb")))
        return 2;
    fseek(in, 0, SEEK_END);
    size = ftell(in);
    rewind(in);
    piece = atoi(argv[2]) ? atoi(argv[2]) : size;
    data  = malloc(piece);
    l     = layout_open(atoi(argv[1]), write_file, out);
    if (!data || !l)
        return 2;

    while (ret >= 0 && (size = fread(data, 1, piece, in)) > 0)
        ret = layout_write(l, data, size);
    if (ret >= 0)
        ret = layout_end(l);
    if (ret < 0)
        fprintf(stderr, "%s\n", av_err2str(ret));

    layout_free(&l);
    free(data);
    fclose(in);
    return fclose(out) || ret < 0;
}
