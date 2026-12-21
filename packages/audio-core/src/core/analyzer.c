/* Analyzer: waveform, loudness */
#include <string.h>

#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavutil/avstring.h>
#include <libavutil/mem.h>
#include <libavutil/opt.h>

#include "context.h"

static AVFilterContext *find_filter(AVFilterGraph *graph, const char *name)
{
    for (unsigned i = 0; i < graph->nb_filters; i++)
        if (!strcmp(graph->filters[i]->filter->name, name))
            return graph->filters[i];

    return NULL;
}

static int read_results(ACContext *c, AVFilterGraph *graph)
{
    AVFilterContext *f;
    int ret;

    if ((f = find_filter(graph, "adumpwave"))) {
        unsigned count;

        if ((ret = av_opt_get_array_size(f->priv, "points", 0, &count)) < 0)
            return ret;

        if (!(c->points = av_calloc(count, sizeof(*c->points))))
            return AVERROR(ENOMEM);

        if ((ret = av_opt_get_array(f->priv, "points", 0, 0, count, AV_OPT_TYPE_FLOAT, c->points)) < 0)
            return ret;

        c->nb_points = count;
    }
    if ((f = find_filter(graph, "ebur128")))
        if (
            (ret = av_opt_get_double(f->priv, "integrated", 0, &c->loudness)) < 0 ||
            (ret = av_opt_get_double(f->priv, "true_peak",  0, &c->true_peak)) < 0
        ) return ret;
    return 0;
}

static int analyze(ACContext *c)
{
    AVFilterGraph *graph = NULL;
    AVFilterContext *src, *sink;
    AVFrame *block, *frame = av_frame_alloc();
    char filters[128] = "";
    int ret;

    if (!frame)
        return AVERROR(ENOMEM);

    if (c->opt.points)
        av_strlcatf(filters, sizeof(filters), "adumpwave=w=%d", c->opt.points);

    if (c->opt.measure)
        av_strlcatf(filters, sizeof(filters), "%sebur128=peak=true:framelog=quiet", *filters ? "," : "");

    if ((ret = open_graph(c, filters, &graph, &src, &sink)) < 0)
        goto end;

    do {
        const int nb_samples = (block = pop_block(c, &c->analysis)) ? block->nb_samples : 0;

        ret = c->stop ? AVERROR_EXIT : av_buffersrc_add_frame(src, block);
        av_frame_free(&block);

        while (ret >= 0 && (ret = av_buffersink_get_frame(sink, frame)) >= 0)
            av_frame_unref(frame);

        c->analyzed += nb_samples;
    } while (ret == AVERROR(EAGAIN));

    if (ret == AVERROR_EOF)
        ret = read_results(c, graph);

end:
    av_frame_free(&frame);
    avfilter_graph_free(&graph);
    return ret;
}

void run_analyzer(ACContext *c)
{
    int ret = analyze(c);

    if (ret < 0)
        fail(c, AC_FAILED, ret);
}
