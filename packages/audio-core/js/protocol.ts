// Messages between the page and the worker. `id` is a track's.

import type { ErrorCode, RawFormat, Result, RunOptions, TrackInfo } from "./types.js";

export interface LoadOptions {
  /** URL of audio-core.js. Its threads are started from there too. */
  coreURL: string;
  wasmURL: string;
  /** AAC encoder threads. */
  encoders: number;
}

/** The streams of a job, numbered as in core.h. */
export const STREAMS = ["audio", "features"] as const;
export type StreamName = (typeof STREAMS)[number];

export type ToWorker =
  | ({ type: "load" } & LoadOptions)
  /** With no file, the input arrives in "chunk" messages. */
  | { type: "open"; id: number; file?: Blob; raw?: RawFormat }
  /** Answers "pull". null is the end of the input. */
  | { type: "chunk"; id: number; chunk: Uint8Array | null }
  | { type: "chunk-failed"; id: number }
  | { type: "run"; id: number; options: RunOptions }
  /** The reader of the output has consumed so many bytes. */
  | { type: "taken"; id: number; stream: StreamName; size: number }
  | { type: "cancel"; id: number };

export type FromWorker =
  | { type: "loaded" }
  | { type: "load-failed"; message: string }
  | { type: "opened"; id: number; info: TrackInfo }
  | { type: "pull"; id: number }
  | { type: "output"; id: number; stream: StreamName; data: Uint8Array<ArrayBuffer> }
  | { type: "progress"; id: number; percent: number }
  /** The last message about a track, whatever became of it. */
  | { type: "finished"; id: number; result: Result }
  | { type: "failed"; id: number; code: ErrorCode; detail?: string };
