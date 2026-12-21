/** What a job writes. */
export type Output = "mp4" | "s16" | "f32" | "none";

/** Headerless PCM has to be described. */
export interface RawFormat {
  /** An FFmpeg demuxer name. */
  format: "s16le" | "f32le";
  sampleRate: number;
  channels: number;
}

export interface OpenOptions {
  /**
   * For a stream of a file that cannot be read front to back, such as an MP4
   * with its index after the audio: read all of it into memory, and open that.
   * true, or the most bytes to hold. Without it, or past that, such a stream
   * fails with "needs-seek", from its first bytes where they tell.
   */
  buffer?: boolean | number;
}

export interface TrackInfo {
  /** FFmpeg's names. */
  format: string;
  codec: string;
  sampleRate: number;
  channels: number;
  /** In seconds. Absent when the file does not say and it cannot be guessed. */
  duration?: number;
  /** False when the duration was worked out from the bit rate. */
  durationIsExact?: boolean;
}

export interface LoudnormOptions {
  /** Integrated loudness, in LUFS. */
  i: number;
  /** Maximum true peak, in dBTP. */
  tp: number;
  /** Loudness range, in LU. */
  lra: number;
}

export interface RunOptions {
  output: Output;
  /** Defaults to the input's. */
  sampleRate?: number;
  /** AAC, in bits per second. Defaults to 160000. */
  bitRate?: number;
  /**
   * MP4 output only. Lays the file out so that it can be encrypted in place, in
   * parts of so many bytes: see src/layout.h. Fails when a fragment, of 10 s,
   * does not fit a part.
   */
  partSize?: number;
  /** Number of waveform points. */
  waveform?: number;
  /** Measure the integrated loudness and the true peak. */
  measure?: boolean;
  /** Extract features for training. See src/features.h, and npyHeader(). */
  features?: boolean;
  /** Normalize the loudness. PCM output only. */
  loudnorm?: LoudnormOptions;
  /** Fail with "too-long" once the audio turns out to be longer. */
  maxSeconds?: number;
}

export interface Result {
  /** Exact, in seconds. */
  duration: number;
  sampleRate: number;
  channels: number;
  /** Values from 0 to 1. The loudest point is 1. */
  waveform?: Float32Array;
  /** In LUFS. -70 for silence. */
  loudness?: number;
  /** In dBTP, null for silence. */
  truePeak?: number | null;
  /** The shape of what Job.features delivered. */
  features?: FeaturesInfo;
  /** In beats per minute, with `features`. */
  tempo?: number;
}

export interface FeaturesInfo {
  /** Features of different versions should not be mixed. */
  version: number;
  rows: number;
  columns: number;
}

export type ErrorCode =
  | "cancelled"
  /** Not audio, or a format this build cannot decode. */
  | "unsupported"
  /** The file cannot be read front to back: open it as a File or Blob, or with `buffer`. */
  | "needs-seek"
  | "too-long"
  | "read-failed"
  | "failed";

export class AudioCoreError extends Error {
  constructor(
    readonly code: ErrorCode,
    detail?: string
  ) {
    super(detail ? `${code}: ${detail}` : code);
    this.name = "AudioCoreError";
  }
}
