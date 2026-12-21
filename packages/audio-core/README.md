# audio-core

Reads audio of almost any format in the browser and, in one pass, turns it into
fragmented MP4 (AAC) or PCM, a waveform, loudness figures and features for
training a genre classifier. The file is read in chunks and never held in
memory: an hour of audio, or 2 GB of it, stays within 64 MB.

It is a small threaded C program on FFmpeg's libraries and fdk-aac, compiled to
WebAssembly. It needs `SharedArrayBuffer`, so the page has to be served with

    Cross-Origin-Opener-Policy: same-origin
    Cross-Origin-Embedder-Policy: require-corp

## Use

```ts
import { AudioCore, npyHeader } from "@ffmpeg/audio-core";

const core = await AudioCore.load();
const track = await core.open(file); // a File, a Blob or a ReadableStream
console.log(track.info); // { format, codec, sampleRate, channels, duration?, durationIsExact? }

const job = track.run(
  { output: "mp4", sampleRate: 44100, waveform: 1800, measure: true, features: true, maxSeconds: 3600 },
  { signal, onProgress: (percent) => {} }
);
// Both streams have to be read, at the same time.
const blobs = Promise.all([new Response(job.audio).blob(), new Response(job.features).blob()]);
blobs.catch(() => {});
// First, because it has the real error: Chrome's Response hides it.
const result = await job.result; // { duration, waveform, loudness, truePeak, tempo, features, ... }
const [audio, rows] = await blobs;
const npy = new Blob([npyHeader(result.features), rows]);
```

- `load()` finds the worker, the core and the wasm beside itself, through
  `import.meta.url`, which Vite and webpack understand. Give it `coreURL` and
  `wasmURL` when they are elsewhere.
- One core runs any number of jobs, also at the same time. If it crashes, all of
  them fail and `core.alive` turns false: load another.
- A track is used up by `run()`. Call `close()` on one that is not run.
- Errors are `AudioCoreError`s with a `code`: see `js/types.ts`. A job stopped
  through `signal` fails with the signal's reason instead.
- A `ReadableStream` is read front to back, which some files do not allow, such
  as an `.m4a` with its index at the end. Those fail with `needs-seek`: an MP4
  as soon as its first bytes show it. With `open(stream, undefined, { buffer })`
  they are read into memory instead, up to `buffer` bytes if it is a number, and
  opened from there. So are small ones, which would mostly stream.
- Loudness is measured, not changed. `loudnorm` changes it, for PCM output.

## Parts

`partSize` is for a server that encrypts the MP4 (CENC `cbcs`) as it is uploaded
in parts of that size. The file then has `free` boxes where encrypting adds
something, 97 bytes after the head and 53 in every fragment, and each part ends
where a fragment does. So a part can be encrypted in place, without the others.
[src/layout.h](src/layout.h) shows the result. Padding makes the file larger: by
3.6% for an hour of audio in parts of 5 MiB.

## Features

One row of 171 half-precision floats for every 512 samples at 22.05 kHz mono.
The columns are listed in [src/features.h](src/features.h). They are librosa's,
with its default settings, except where those look at the whole file first:

- Decibels are not clipped to 80 below the loudest (`top_db=None`).
- Chroma assumes A4 = 440 Hz (`tuning=0`).
- The tempo is worked out from onsets that are not clipped either.

The audio is resampled by FFmpeg, not soxr, so values near 11 kHz differ from
those of `librosa.load()`. `result.features.version` changes whenever these
definitions do. Do not mix versions in one training set.

## How it works

```
worker event loop (never blocks)
   | chunks in                                          ^ chunks out
 reader: demux, decode, resample -+-> encoders, 10 s each -> writer: MP4, its layout
                                  +-> analyzer: waveform, loudness
                                  `-> extractor: features
```

One AAC encoder cannot use several threads, so several encode different parts of
the audio. Each starts 1.5 s early and throws that away, which makes the joins
as good as the rest: `test/joins.py` measures that. [src/core/context.h](src/core/context.h)
has the details, and each thread has a file of its own next to it.

AAC has two decoders: FFmpeg's own, and fdk-aac's for what that one lacks, which
is all xHE-AAC and some rare kinds such as ELD with SBR. The level and dynamics
that xHE-AAC asks players to apply are left alone.

## Build and test

    make audio-core                          # in the root: the wasm, with Docker
    npm run build && npm test                # here: the TypeScript, and tests under Node
    node test/serve.mjs                      # then open http://127.0.0.1:3002/test/browser.html

The core also builds natively, which is how `test/*.py` check it against the
`ffmpeg` command line and librosa, and how it runs under AddressSanitizer and
ThreadSanitizer. Each script says what it needs at its top.

    build/ffmpeg-audio.sh <FFmpeg source> <build dir> native
    cmake -S packages/audio-core -B build-native \
      -DFFMPEG_SOURCE=<FFmpeg source> -DFFMPEG_BUILD=<build dir> -DFDK_AAC=<prefix>

### FFmpeg's test files

FFmpeg's FATE suite has hundreds of odd and damaged audio files. Opening each as
a file and as a stream shows whether a stream gives the same, and whether
`needs-seek` is right when it does not: the cases this was tuned on are an MP4
with its index at the end, APE, WavPack with more than two channels, a WAV with
its data first, and files without a stream that can be decoded.

    test/fate.sh                             # the audio of it, 550 MB, into test/fate
    python3 test/fate.py <native host>       # every file with the native host
    node test/serve.mjs                      # then open http://127.0.0.1:3002/test/fate.html

`fate.py` compares the core alone, as a file and with `--stream`. `fate.html`
goes through `AudioCore.open()`, so it also checks what `open()` adds to a
stream: the look at an MP4's first boxes, and `buffer`. Each takes a few
minutes, lists the files it finds wrong, and knows which ones are wrong
already, and why. Add to that list only with a reason.

FFmpeg is the `wasm9.1` tag of our fork, for its `adumpwave` filter. The old
`ffmpeg-core` stays on `wasm8.1`.
