/*
 * Audio features for training a genre classifier, as librosa defines them:
 * 22.05 kHz mono, FFT 2048, hop 512, centred Hann window.
 *
 * One row of FEATURES_COLUMNS half-precision floats, little endian, for each
 * hop:
 *
 *     0  128  log-mel spectrogram, in dB
 *   128   20  MFCC
 *   148   12  chroma
 *   160    7  spectral contrast, in dB
 *   167    1  spectral centroid, in Hz
 *   168    1  spectral rolloff (85%), in Hz
 *   169    1  zero crossing rate
 *   170    1  RMS
 *
 * librosa's defaults look at the whole file in two places, which a stream
 * cannot: decibels are not clipped to 80 below the maximum (top_db=None), and
 * chroma assumes A4 = 440 Hz (tuning=0). Bump FEATURES_VERSION when a change
 * here makes new features differ from old ones.
 */
#ifndef AUDIO_CORE_FEATURES_H
#define AUDIO_CORE_FEATURES_H

#include <stdint.h>

#define FEATURES_VERSION 1
#define FEATURES_COLUMNS 171

typedef struct Features Features;

/* write() returns less than 0 to stop. */
Features *features_open(int sample_rate, int (*write)(void *opaque, const uint8_t *data, int size), void *opaque);
int features_add(Features *f, const float *const *channels, int nb_channels, int nb_samples);
/* Writes the last rows, and gives their total number and the tempo in BPM. */
int features_finish(Features *f, int64_t *rows, double *tempo);
void features_close(Features *f);

#endif
