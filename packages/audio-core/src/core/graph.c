/* Filter graphs, as the writer and the analyzer use them */
#include <stdio.h>

#include <libavutil/mem.h>

#include "context.h"

/* Builds "abuffer, <filters>, abuffersink" for the blocks of this context. */
int open_graph(ACContext *c, const char *filters, AVFilterGraph **out,
               AVFilterContext **src, AVFilterContext **sink)
{
    AVFilterInOut *inputs = avfilter_inout_alloc(), *outputs = avfilter_inout_alloc();
    AVFilterGraph *graph = avfilter_graph_alloc();

    char args[256], layout[128];
    int ret = AVERROR(ENOMEM);

    *out = graph;

    if (!graph || !inputs || !outputs)
        goto end;

    graph->nb_threads = 1;

    if ((ret = av_channel_layout_describe(&c->layout, layout, sizeof(layout))) < 0)
        goto end;

    snprintf(args, sizeof(args), "time_base=1/%d:sample_rate=%d:sample_fmt=fltp:channel_layout=%s",
             c->rate, c->rate, layout);

    if ((ret = avfilter_graph_create_filter(src, avfilter_get_by_name("abuffer"), "in", args, NULL, graph)) < 0 ||
        (ret = avfilter_graph_create_filter(sink, avfilter_get_by_name("abuffersink"), "out", NULL, NULL, graph)) < 0)
        goto end;

    /* Named as seen from the filters in between. */
    outputs->name       = av_strdup("in");
    outputs->filter_ctx = *src;
    inputs->name        = av_strdup("out");
    inputs->filter_ctx  = *sink;

    if (!outputs->name || !inputs->name) {
        ret = AVERROR(ENOMEM);
        goto end;
    }

    if ((ret = avfilter_graph_parse_ptr(graph, filters, &inputs, &outputs, NULL)) >= 0)
        ret = avfilter_graph_config(graph, NULL);

end:
    avfilter_inout_free(&inputs);
    avfilter_inout_free(&outputs);
    return ret;
}
