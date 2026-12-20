#include <float.h>
#include <math.h>
#include <string.h>

#include <libavutil/channel_layout.h>
#include <libavutil/common.h>
#include <libavutil/error.h>
#include <libavutil/mathematics.h>
#include <libavutil/mem.h>
#include <libavutil/tx.h>
#include <libswresample/swresample.h>

#include "features.h"

#define RATE      22050
#define FFT       2048
#define HOP       512
#define BINS      (FFT / 2 + 1)
#define MELS      128
#define MFCCS     20
#define CHROMA    12
#define BANDS     7             /* of the spectral contrast */
#define MAX_QUANTILE 16
#define ROLLOFF   0.85
#define AMIN      1e-10f        /* of power_to_db() */

#define BATCH     64            /* rows written at once */
#define MIX       1024          /* samples mixed down at once */

/* Tempo: autocorrelation of 8 s of onset strength around every row. */
#define TEMPO_WIN 344           /* 8 s in rows, rounded down */
#define TEMPO_FFT 1024
#define TEMPO_MAX 320.0
#define TEMPO_START 120.0

typedef struct Band {
    int start, end;             /* bins */
    int quantile;               /* how many bins count as peak and as valley */
} Band;

struct Features {
    int (*write)(void *opaque, const uint8_t *data, int size);
    void *opaque;
    SwrContext *swr;

    /* The window around the next row, of which count samples are filled in.
     * Those from first to last are audio, the others are padding. */
    float samples[FFT];
    int count, first, last;
    int64_t nb_samples;
    int64_t rows;

    AVTXContext *tx;
    av_tx_fn fft;
    float *windowed;
    AVComplexFloat *spectrum;
    float power[BINS], magnitude[BINS];

    float window[FFT];
    float mel[MELS][BINS];
    int mel_start[MELS], mel_end[MELS];
    float dct[MELS][MFCCS];
    float chroma[BINS][CHROMA];
    Band bands[BANDS];

    float previous[MELS];       /* the last row's log-mel */
    float *onset;
    unsigned onset_size;

    uint8_t out[BATCH][FEATURES_COLUMNS * 2];
    int nb_out;
};

/* ------------------------------------------------------------------------ */
/* Tables, as in librosa/filters.py */

static double mel_to_hz(double mel)
{
    const double step = 200.0 / 3, log_start = 1000.0 / step, log_step = log(6.4) / 27;
    return mel >= log_start ? 1000.0 * exp(log_step * (mel - log_start)) : mel * step;
}

static double hz_to_mel(double hz)
{
    const double step = 200.0 / 3, log_step = log(6.4) / 27;
    return hz >= 1000.0 ? 1000.0 / step + log(hz / 1000.0) / log_step : hz / step;
}

static void init_mel(Features *f)
{
    const double top = hz_to_mel(RATE / 2.0);

    for (int m = 0; m < MELS; m++) {
        const double low  = mel_to_hz(top *  m      / (MELS + 1));
        const double mid  = mel_to_hz(top * (m + 1) / (MELS + 1));
        const double high = mel_to_hz(top * (m + 2) / (MELS + 1));

        f->mel_start[m] = BINS;

        for (int k = 0; k < BINS; k++) {
            const double hz = k * (double)RATE / FFT;
            const double weight = FFMIN((hz - low) / (mid - low), (high - hz) / (high - mid));

            if (weight <= 0)
                continue;

            f->mel[m][k] = weight * 2 / (high - low);
            f->mel_start[m] = FFMIN(f->mel_start[m], k);
            f->mel_end[m]   = k + 1;
        }
    }
}

static void init_dct(Features *f)
{
    for (int m = 0; m < MELS; m++)
        for (int k = 0; k < MFCCS; k++)
            f->dct[m][k] = sqrt((k ? 2.0 : 1.0) / MELS) * cos(M_PI * k * (2 * m + 1) / (2 * MELS));
}

/* The pitch of a bin, in semitones above A0. */
static double pitch(int bin)
{
    if (!bin)
        return pitch(1) - 1.5 * CHROMA;

    return CHROMA * log2(bin * (double)RATE / FFT / (440.0 / 16));
}

static void init_chroma(Features *f)
{
    for (int k = 0; k < BINS; k++) {
        const double width  = FFMAX(pitch(k + 1) - pitch(k), 1.0);
        const double octave = (pitch(k) / CHROMA - 5.0) / 2;
        double weights[CHROMA], norm = 0;

        for (int c = 0; c < CHROMA; c++) {
            double d = fmod(pitch(k) - c + CHROMA / 2 + 10 * CHROMA, CHROMA) - CHROMA / 2;
            weights[c] = exp(-0.5 * (2 * d / width) * (2 * d / width));
            norm += weights[c] * weights[c];
        }

        /* librosa starts at C, the formula at A. */
        for (int c = 0; c < CHROMA; c++)
            f->chroma[k][c] = weights[(c + 3) % CHROMA] / sqrt(norm) * exp(-0.5 * octave * octave);
    }
}

static void init_bands(Features *f)
{
    for (int b = 0; b < BANDS; b++) {
        const double low  = b ? 200.0 * (1 << (b - 1)) : 0;
        const double high = 200.0 * (1 << b);
        int start = BINS, end = 0;

        for (int k = 0; k < BINS; k++) {
            const double hz = k * (double)RATE / FFT;

            if (hz >= low && hz <= high) {
                start = FFMIN(start, k);
                end   = k + 1;
            }
        }

        if (b)
            start--;

        if (b == BANDS - 1)
            end = BINS;

        f->bands[b].quantile = av_clip(lrint(0.02 * (end - start)), 1, MAX_QUANTILE);
        f->bands[b].start    = start;
        f->bands[b].end      = b < BANDS - 1 ? end - 1 : end;
    }
}

/* ------------------------------------------------------------------------ */

static inline float to_db(float power)
{
    return 10 * log10f(FFMAX(power, AMIN));
}

/* Rounds to nearest, ties to even, like NumPy. */
static inline uint16_t to_half(float value)
{
    union { float f; uint32_t u; } v = { value };
    const uint32_t sign = v.u >> 16 & 0x8000;

    v.u &= 0x7fffffff;

    if (v.u >= 0x47800000)              /* too large */
        return sign | (v.u > 0x7f800000 ? 0x7e00 : 0x7c00);

    if (v.u < 0x38800000) {             /* subnormal: let the addition round */
        v.f += 0.5f;
        return sign | (v.u - 0x3f000000);
    }

    return sign | (v.u - 0x38000000 + 0xfff + (v.u >> 13 & 1)) >> 13;
}

/* Keeps the count largest values, the smallest of them first. */
static inline void keep_largest(float *kept, int count, float value)
{
    int i = 0;

    if (value <= kept[0])
        return;

    for (; i + 1 < count && kept[i + 1] < value; i++)
        kept[i] = kept[i + 1];

    kept[i] = value;
}

static float contrast(const float *magnitude, const Band *band)
{
    float peak[MAX_QUANTILE], valley[MAX_QUANTILE];     /* the valley negated */
    float peaks = 0, valleys = 0;

    for (int i = 0; i < band->quantile; i++)
        peak[i] = valley[i] = -FLT_MAX;

    for (int k = band->start; k < band->end; k++) {
        keep_largest(peak,   band->quantile,  magnitude[k]);
        keep_largest(valley, band->quantile, -magnitude[k]);
    }

    for (int i = 0; i < band->quantile; i++) {
        peaks   += peak[i];
        valleys -= valley[i];
    }

    return to_db(peaks / band->quantile) - to_db(valleys / band->quantile);
}

static int flush_rows(Features *f)
{
    const int size = f->nb_out * sizeof(f->out[0]);

    f->nb_out = 0;

    return size ? f->write(f->opaque, f->out[0], size) : 0;
}

/* One row, from the window in f->samples. */
static int add_row(Features *f)
{
    float row[FEATURES_COLUMNS], *out = row;
    float energy = 0, rise = 0, max = 0;
    double total = 0, weighted = 0, sum = 0;
    int crossings = 0, k;

    for (int i = 0; i < FFT; i++)
        f->windowed[i] = f->samples[i] * f->window[i];

    f->fft(f->tx, f->spectrum, f->windowed, sizeof(float));

    for (k = 0; k < BINS; k++)
        f->power[k] = f->spectrum[k].re * f->spectrum[k].re + f->spectrum[k].im * f->spectrum[k].im;

    for (k = 0; k < BINS; k++)
        f->magnitude[k] = sqrtf(f->power[k]);

    /* Log-mel, and how much louder it got since the last row */
    for (int m = 0; m < MELS; m++) {
        float mel = 0;

        for (k = f->mel_start[m]; k < f->mel_end[m]; k++)
            mel += f->mel[m][k] * f->power[k];

        out[m] = to_db(mel);
        rise += FFMAX(out[m] - f->previous[m], 0);
        f->previous[m] = out[m];
    }
    out += MELS;

    /* MFCC */
    memset(out, 0, MFCCS * sizeof(*out));

    for (int m = 0; m < MELS; m++)
        for (int c = 0; c < MFCCS; c++)
            out[c] += f->dct[m][c] * row[m];

    out += MFCCS;

    /* Chroma, relative to the strongest */
    memset(out, 0, CHROMA * sizeof(*out));

    for (k = 0; k < BINS; k++)
        for (int c = 0; c < CHROMA; c++)
            out[c] += f->chroma[k][c] * f->power[k];

    for (int c = 0; c < CHROMA; c++)
        max = FFMAX(max, out[c]);

    if (max > FLT_MIN)
        for (int c = 0; c < CHROMA; c++)
            out[c] /= max;

    out += CHROMA;

    for (int b = 0; b < BANDS; b++)
        *out++ = contrast(f->magnitude, &f->bands[b]);

    /* Centroid and rolloff */
    for (k = 0; k < BINS; k++) {
        total    += f->magnitude[k];
        weighted += f->magnitude[k] * (double)k;
    }

    *out++ = total > FLT_MIN ? weighted / total * RATE / FFT : 0;

    for (k = 0; k < BINS - 1; k++) {
        sum += f->magnitude[k];

        if (sum >= ROLLOFF * total)
            break;
    }

    *out++ = k * (float)RATE / FFT;

    /* Zero crossing rate: values next to zero count as positive */
    for (int i = f->first + 1; i < f->last; i++)
        crossings += (f->samples[i] < -1e-10f) != (f->samples[i - 1] < -1e-10f);

    *out++ = crossings / (float)FFT;

    for (int i = 0; i < FFT; i++)
        energy += f->samples[i] * f->samples[i];

    *out++ = sqrtf(energy / FFT);

    for (int i = 0; i < FEATURES_COLUMNS; i++) {
        const uint16_t half = to_half(row[i]);
        f->out[f->nb_out][2 * i]     = half;
        f->out[f->nb_out][2 * i + 1] = half >> 8;
    }

    f->nb_out++;

    /* The onset strength */
    float *onset = av_fast_realloc(f->onset, &f->onset_size, (f->rows + 1) * sizeof(*onset));
    if (!onset)
        return AVERROR(ENOMEM);

    f->onset = onset;
    onset[f->rows] = f->rows ? rise / MELS : 0;
    f->rows++;

    /* Move on by one hop. */
    memmove(f->samples, f->samples + HOP, (FFT - HOP) * sizeof(*f->samples));

    f->count -= HOP;
    f->first  = FFMAX(f->first - HOP, 0);
    f->last   = FFMAX(f->last  - HOP, 0);

    return f->nb_out == BATCH ? flush_rows(f) : 0;
}

static int add_samples(Features *f, const float *samples, int count)
{
    int ret;

    f->nb_samples += count;

    while (count) {
        const int n = FFMIN(count, FFT - f->count);

        memcpy(f->samples + f->count, samples, n * sizeof(*samples));
        f->count += n;
        f->last   = f->count;
        samples  += n;
        count    -= n;

        if (f->count == FFT && (ret = add_row(f)) < 0)
            return ret;
    }
    return 0;
}

/* With no samples, gets out what the resampler still holds. */
static int resample(Features *f, const float *mono, int nb_samples)
{
    float out[MIX];
    const uint8_t *in = (const uint8_t *)mono;
    uint8_t *to = (uint8_t *)out;

    int ret = swr_convert(f->swr, &to, MIX, mono ? &in : NULL, nb_samples);

    while (ret > 0) {
        int err = add_samples(f, out, ret);

        if (err < 0)
            return err;

        /* Not NULL, which would mean the end. */
        ret = swr_convert(f->swr, &to, MIX, mono ? &in : NULL, 0);
    }
    return ret;
}

int features_add(Features *f, const float *const *channels, int nb_channels, int nb_samples)
{
    float mono[MIX];
    int ret = 0;

    for (int pos = 0; pos < nb_samples && ret >= 0; pos += MIX) {
        const int n = FFMIN(MIX, nb_samples - pos);

        memcpy(mono, channels[0] + pos, n * sizeof(*mono));

        for (int c = 1; c < nb_channels; c++)
            for (int i = 0; i < n; i++)
                mono[i] += channels[c][pos + i];

        if (nb_channels > 1)
            for (int i = 0; i < n; i++)
                mono[i] /= nb_channels;

        ret = resample(f, mono, n);
    }

    return ret;
}

/* ------------------------------------------------------------------------ */
/* Tempo, as in librosa.feature.tempo() */

/* librosa puts the strength of a rise two rows later. */
static float onset_at(const Features *f, int64_t row)
{
    const int half = TEMPO_WIN / 2;

    if (row < f->rows)
        return row >= 3 ? f->onset[row - 2] : 0;

    /* Fades out after the end. */
    return f->rows >= 4 ? f->onset[f->rows - 3] * (float)(half - 1 - (row - f->rows)) / half : 0;
}

static int find_tempo(Features *f, double *tempo)
{
    AVTXContext *forward = NULL, *inverse = NULL;
    av_tx_fn fft, ifft;

    const float one = 1;
    float window[TEMPO_WIN];
    double mean[TEMPO_WIN] = { 0 }, best = -INFINITY;

    float *x = av_malloc((TEMPO_FFT + 2) * sizeof(*x));
    AVComplexFloat *s = av_malloc((TEMPO_FFT / 2 + 1) * sizeof(*s));

    int ret = AVERROR(ENOMEM);

    if (
        !x || !s ||
        (ret = av_tx_init(&forward, &fft,  AV_TX_FLOAT_RDFT, 0, TEMPO_FFT, &one, 0)) < 0 ||
        (ret = av_tx_init(&inverse, &ifft, AV_TX_FLOAT_RDFT, 1, TEMPO_FFT, &one, 0)) < 0
    )
        goto end;

    for (int i = 0; i < TEMPO_WIN; i++)
        window[i] = 0.5 - 0.5 * cos(2 * M_PI * i / TEMPO_WIN);

    for (int64_t row = 0; row < f->rows; row++) {
        float max = 0;

        for (int i = 0; i < TEMPO_WIN; i++)
            x[i] = onset_at(f, row - TEMPO_WIN / 2 + i) * window[i];

        memset(x + TEMPO_WIN, 0, (TEMPO_FFT - TEMPO_WIN) * sizeof(*x));

        fft(forward, s, x, sizeof(float));

        for (int i = 0; i <= TEMPO_FFT / 2; i++) {
            s[i].re = s[i].re * s[i].re + s[i].im * s[i].im;
            s[i].im = 0;
        }

        ifft(inverse, x, s, sizeof(AVComplexFloat));

        for (int i = 0; i < TEMPO_WIN; i++)
            max = FFMAX(max, fabsf(x[i]));

        if (max > FLT_MIN)
            for (int i = 0; i < TEMPO_WIN; i++)
                mean[i] += x[i] / max;
    }

    *tempo = 0;

    for (int i = 1; i < TEMPO_WIN; i++) {
        const double bpm = 60.0 * RATE / (HOP * i), octaves = log2(bpm / TEMPO_START);
        const double score = log1p(1e6 * mean[i] / f->rows) - 0.5 * octaves * octaves;

        if (bpm < TEMPO_MAX && score > best) {
            best   = score;
            *tempo = bpm;
        }
    }
    ret = 0;

end:
    av_tx_uninit(&forward);
    av_tx_uninit(&inverse);
    av_free(x);
    av_free(s);
    return ret;
}

/* ------------------------------------------------------------------------ */

int features_finish(Features *f, int64_t *rows, double *tempo)
{
    int ret = resample(f, NULL, 0);

    if (ret < 0)
        return ret;

    *rows = 1 + f->nb_samples / HOP;

    while (f->rows < *rows) {
        memset(f->samples + f->count, 0, (FFT - f->count) * sizeof(*f->samples));
        f->count = FFT;

        if ((ret = add_row(f)) < 0)
            return ret;
    }

    if ((ret = flush_rows(f)) < 0)
        return ret;

    return find_tempo(f, tempo);
}

Features *features_open(int sample_rate, int (*write)(void *opaque, const uint8_t *data, int size), void *opaque)
{
    const AVChannelLayout mono = AV_CHANNEL_LAYOUT_MONO;
    const float one = 1;


    Features *f = av_mallocz(sizeof(*f));

    if (!f)
        return NULL;

    f->write    = write;
    f->opaque   = opaque;

    /* The first row is centred on the first sample. */
    f->count    = f->first = f->last = FFT / 2;
    f->windowed = av_malloc((FFT + 2) * sizeof(*f->windowed));
    f->spectrum = av_malloc(BINS * sizeof(*f->spectrum));

    if (
        !f->windowed || !f->spectrum ||
        av_tx_init(&f->tx, &f->fft, AV_TX_FLOAT_RDFT, 0, FFT, &one, 0) < 0 ||
        swr_alloc_set_opts2(&f->swr, &mono, AV_SAMPLE_FMT_FLT, RATE, &mono, AV_SAMPLE_FMT_FLT, sample_rate, 0, NULL) < 0 ||
        swr_init(f->swr) < 0
    ) {
        features_close(f);
        return NULL;
    }

    for (int i = 0; i < FFT; i++)
        f->window[i] = 0.5 - 0.5 * cos(2 * M_PI * i / FFT);

    init_mel(f);
    init_dct(f);
    init_chroma(f);
    init_bands(f);

    return f;
}

void features_close(Features *f)
{
    if (!f)
        return;

    av_tx_uninit(&f->tx);
    swr_free(&f->swr);
    av_free(f->windowed);
    av_free(f->spectrum);
    av_free(f->onset);
    av_free(f);
}
