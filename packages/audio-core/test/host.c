/*
 * Runs the core natively, for tests.
 *
 *   host [options] <input> [<output>]
 *
 *   --pcm s16|f32        write PCM instead of MP4
 *   --none               only analyze
 *   --rate N             output sample rate (44100)
 *   --encoders N         AAC encoder threads (4)
 *   --part-size N        lay the MP4 out for encryption in such parts
 *   --points N           print the waveform, as csv
 *   --measure            measure the loudness
 *   --features FILE      write the features, without a header
 *   --loudnorm           normalize the loudness, as for recorder takes
 *   --max-seconds N
 *   --raw FMT:RATE:CH    headerless input
 *   --stream             deliver the input front to back only, size unknown
 *   --progress           print the percentage whenever it changes
 *   --cancel-after US    cancel after so many microseconds
 *   --unread             never take any output
 *   --repeat N           do it all N times in one process
 *
 * Prints the core's JSON, one line each for ac_info() and ac_result(). The
 * exit status is 0 when the core said so, else 10 - its status.
 */
#include <getopt.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <libavutil/log.h>
#include <libavutil/mem.h>

#include "../src/core.h"

typedef struct Host {
    ACContext *core;
    FILE *in, *out, *features;
    int seekable;
    int unread;

    /* Reads are answered by a thread of their own, as a browser would. */
    pthread_mutex_t lock;
    pthread_cond_t changed;
    struct { int slot, size; int64_t pos; uint8_t *data; } reads[2];
    int nb_reads;
    int64_t stream_pos;
    int opened, finished;
} Host;

static void host_read(void *opaque, int slot, int64_t pos, uint8_t *data, int size)
{
    Host *h = opaque;
    pthread_mutex_lock(&h->lock);
    h->reads[h->nb_reads].slot = slot;
    h->reads[h->nb_reads].size = size;
    h->reads[h->nb_reads].pos  = pos;
    h->reads[h->nb_reads].data = data;
    h->nb_reads++;
    pthread_cond_broadcast(&h->changed);
    pthread_mutex_unlock(&h->lock);
}

static void host_output(void *opaque, int stream, uint8_t *data, int size)
{
    Host *h = opaque;
    if (h->out && stream == AC_STREAM_AUDIO)
        fwrite(data, 1, size, h->out);
    if (h->features && stream == AC_STREAM_FEATURES)
        fwrite(data, 1, size, h->features);
    av_free(data);
    if (!h->unread)
        ac_output_taken(h->core, stream, size);
}

static void host_event(void *opaque, int event)
{
    Host *h = opaque;
    pthread_mutex_lock(&h->lock);
    if (event == AC_EVENT_OPENED)
        h->opened = 1;
    else
        h->finished = 1;
    pthread_cond_broadcast(&h->changed);
    pthread_mutex_unlock(&h->lock);
}

static void *canceller(void *opaque)
{
    void **args = opaque;
    usleep(*(int *)args[1]);
    ac_cancel(args[0]);
    return NULL;
}

static int run(Host *h, const ACInput *input, const ACOptions *opt, int progress, int cancel_after)
{
    const ACHost host = { h, host_read, host_output, host_event };
    pthread_t cancel_thread;
    void *cancel_args[2];
    int started = 0, percent = -2, status = -99, count;
    const float *points;

    h->opened = h->finished = h->nb_reads = 0;
    h->stream_pos = 0;
    pthread_mutex_lock(&h->lock);
    h->core = ac_open(&host, input);
    if (!h->core)
        return -6;
    if (cancel_after >= 0) {
        cancel_args[0] = h->core;
        cancel_args[1] = &cancel_after;
        pthread_create(&cancel_thread, NULL, canceller, cancel_args);
    }

    while (!h->finished || h->nb_reads) {
        if (h->nb_reads) {
            const int slot = h->reads[0].slot, size = h->reads[0].size;
            const int64_t pos = h->reads[0].pos;
            uint8_t *data = h->reads[0].data;

            h->nb_reads--;
            h->reads[0] = h->reads[1];
            pthread_mutex_unlock(&h->lock);
            if (h->seekable)
                fseeko(h->in, pos, SEEK_SET);
            else if (pos != h->stream_pos && !feof(h->in)) {
                fprintf(stderr, "out of order read\n");
                abort();
            }
            count = fread(data, 1, size, h->in);
            h->stream_pos = pos + count;
            ac_input_ready(h->core, slot, count);
            pthread_mutex_lock(&h->lock);
        } else if (h->opened && !started) {
            started = 1;
            pthread_mutex_unlock(&h->lock);
            if (cancel_after < 0)
                printf("%s\n", ac_info(h->core));
            ac_start(h->core, opt);
            pthread_mutex_lock(&h->lock);
        } else {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += 2000000;
            if (ts.tv_nsec >= 1000000000)
                ts.tv_sec++, ts.tv_nsec -= 1000000000;
            pthread_cond_timedwait(&h->changed, &h->lock, &ts);
        }
        if (progress && started && ac_progress(h->core) != percent)
            printf("progress %d\n", percent = ac_progress(h->core));
    }
    pthread_mutex_unlock(&h->lock);

    if (cancel_after >= 0)
        pthread_join(cancel_thread, NULL);
    else
        printf("%s\n", ac_result(h->core));
    sscanf(ac_result(h->core), "{\"status\":%d", &status);
    if (!status && (points = ac_points(h->core, &count)) && cancel_after < 0)
        for (int i = 0; i < count; i++)
            printf(i == count - 1 ? "%f\n" : "%f,", points[i]);
    ac_close(h->core);
    return status;
}

int main(int argc, char **argv)
{
    enum { PCM = 1, NONE, RATE, ENCODERS, POINTS, MEASURE, LOUDNORM, MAX, RAW, STREAM,
           PROGRESS, CANCEL, UNREAD, REPEAT, FEATURES, PART_SIZE };
    static const struct option options[] = {
        { "pcm", 1, 0, PCM }, { "none", 0, 0, NONE }, { "rate", 1, 0, RATE },
        { "encoders", 1, 0, ENCODERS }, { "points", 1, 0, POINTS },
        { "measure", 0, 0, MEASURE }, { "loudnorm", 0, 0, LOUDNORM }, { "max-seconds", 1, 0, MAX },
        { "raw", 1, 0, RAW }, { "stream", 0, 0, STREAM }, { "progress", 0, 0, PROGRESS },
        { "cancel-after", 1, 0, CANCEL }, { "unread", 0, 0, UNREAD }, { "repeat", 1, 0, REPEAT },
        { "features", 1, 0, FEATURES }, { "part-size", 1, 0, PART_SIZE }, { 0 },
    };
    ACOptions opt = { .output = AC_OUTPUT_MP4, .sample_rate = 44100, .bit_rate = 160000, .encoders = 4,
                      .loudnorm_i = -14, .loudnorm_tp = -1.5, .loudnorm_lra = 11 };
    ACInput input = { .size = -1, .seekable = 1 };
    Host h = { .seekable = 1, .lock = PTHREAD_MUTEX_INITIALIZER, .changed = PTHREAD_COND_INITIALIZER };
    int progress = 0, cancel_after = -1, repeat = 1, status = 0, o;
    static char raw_format[32];

    av_log_set_level(getenv("AC_LOG") ? atoi(getenv("AC_LOG")) : AV_LOG_QUIET);
    while ((o = getopt_long(argc, argv, "", options, NULL)) != -1) {
        switch (o) {
        case PCM:      opt.output = strcmp(optarg, "f32") ? AC_OUTPUT_PCM_S16 : AC_OUTPUT_PCM_F32; break;
        case NONE:     opt.output = AC_OUTPUT_NONE; break;
        case RATE:     opt.sample_rate = atoi(optarg); break;
        case ENCODERS: opt.encoders = atoi(optarg); break;
        case PART_SIZE: opt.part_size = atoi(optarg); break;
        case POINTS:   opt.points = atoi(optarg); break;
        case MEASURE:  opt.measure = 1; break;
        case LOUDNORM: opt.loudnorm = 1; break;
        case MAX:      opt.max_seconds = atof(optarg); break;
        case RAW:
            sscanf(optarg, "%31[^:]:%d:%d", raw_format, &input.sample_rate, &input.channels);
            input.format = raw_format;
            break;
        case STREAM:   h.seekable = input.seekable = 0; break;
        case PROGRESS: progress = 1; break;
        case CANCEL:   cancel_after = atoi(optarg); break;
        case UNREAD:   h.unread = 1; break;
        case REPEAT:   repeat = atoi(optarg); break;
        case FEATURES: opt.features = 1; h.features = fopen(optarg, "wb"); break;
        default:       return 2;
        }
    }
    if (optind >= argc || !(h.in = fopen(argv[optind], "rb"))) {
        perror("input");
        return 2;
    }
    if (h.seekable) {
        input.name = argv[optind];
        fseeko(h.in, 0, SEEK_END);
        input.size = ftello(h.in);
    }
    for (int i = 0; i < repeat; i++) {
        rewind(h.in);
        if (optind + 1 < argc)
            h.out = fopen(argv[optind + 1], "wb");
        status = run(&h, &input, &opt, progress, cancel_after < 0 ? -1 : cancel_after ? rand() % cancel_after : 0);
        if (h.out)
            fclose(h.out);
        h.out = NULL;
    }
    fclose(h.in);
    if (h.features)
        fclose(h.features);
    return status ? 10 - status : 0;
}
