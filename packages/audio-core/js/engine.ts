// The worker's side: an event loop that never blocks. It feeds the core's
// threads with input and passes on what they produce.

import { STREAMS, type FromWorker, type LoadOptions, type ToWorker } from "./protocol.js";
import type { ErrorCode, RawFormat, Result, RunOptions, TrackInfo } from "./types.js";

/** The parts of the Emscripten module that are used here. Pointers are numbers. */
interface CoreModule {
  wasmMemory: WebAssembly.Memory;
  UTF8ToString(ptr: number): string;
  stringToNewUTF8(text: string): number;
  _malloc(size: number): number;
  _free(ptr: number): void;
  _wasm_open(
    id: number, size: number, seekable: number, name: number, format: number, rate: number, channels: number
  ): number;
  _wasm_start(
    ctx: number, output: number, rate: number, bitRate: number, encoders: number, partSize: number,
    points: number, measure: number, features: number, maxSeconds: number,
    loudnorm: number, i: number, tp: number, lra: number
  ): number;
  _wasm_free(ptr: number): void;
  _ac_input_ready(ctx: number, slot: number, size: number): void;
  _ac_output_taken(ctx: number, stream: number, size: number): void;
  _ac_progress(ctx: number): number;
  _ac_info(ctx: number): number;
  _ac_result(ctx: number): number;
  _ac_points(ctx: number, count: number): number;
  _ac_cancel(ctx: number): void;
  _ac_close(ctx: number): void;
}

// The enums of core.h.
const EVENT_OPENED = 1;
const OUTPUTS = { none: 0, mp4: 1, s16: 2, f32: 3 };
const ERRORS: Record<number, ErrorCode> = {
  [-1]: "cancelled",
  [-2]: "unsupported",
  [-3]: "needs-seek",
  [-4]: "too-long",
  [-5]: "read-failed",
};

const PROGRESS_MS = 100;
const PAGE = 64 * 1024;
const INITIAL_MEMORY = 64 * 1024 * 1024;

interface ReadRequest {
  slot: number;
  data: number;
  size: number;
  filled: number;
}

interface Track {
  ctx: number;
  file?: Blob;
  /** Only without a file. */
  requests: ReadRequest[];
  chunk?: Uint8Array;
  pulling: boolean;
  ended: boolean;
  failed: boolean;
  timer?: ReturnType<typeof setInterval>;
  percent: number;
}

/**
 * Shared memory has to state a maximum, and some devices reserve all of it at
 * once and refuse when it is too much.
 */
const createMemory = (): WebAssembly.Memory => {
  for (let maximum = 512 * 1024 * 1024; ; maximum /= 2) {
    try {
      return new WebAssembly.Memory({ initial: INITIAL_MEMORY / PAGE, maximum: maximum / PAGE, shared: true });
    } catch (error) {
      if (maximum <= 2 * INITIAL_MEMORY) throw error;
    }
  }
};

export type Engine = (message: Exclude<ToWorker, { type: "load" }>) => void;

export const createEngine = async (
  { coreURL, wasmURL, encoders }: LoadOptions,
  post: (message: FromWorker, transfer?: Transferable[]) => void
): Promise<Engine> => {
  const tracks = new Map<number, Track>();

  // The memory can grow at any time, in any thread, so views are not kept.
  const view = (ptr: number, size: number) => new Uint8Array(core.wasmMemory.buffer, ptr, size);

  const answer = (track: Track, slot: number, size: number) => core._ac_input_ready(track.ctx, slot, size);

  /** Fills the oldest request from the chunks of a stream, asking for more as needed. */
  const feed = (id: number, track: Track) => {
    while (track.requests.length) {
      const request = track.requests[0];
      if (track.chunk) {
        const part = track.chunk.subarray(0, request.size - request.filled);
        view(request.data + request.filled, part.length).set(part);
        request.filled += part.length;
        track.chunk = part.length < track.chunk.length ? track.chunk.subarray(part.length) : undefined;
      }
      if (request.filled === request.size || track.ended || track.failed) {
        track.requests.shift();
        answer(track, request.slot, track.failed ? -1 : request.filled);
      } else if (!track.chunk) {
        if (!track.pulling) post({ type: "pull", id });
        track.pulling = true;
        return;
      }
    }
  };

  const finish = (id: number, track: Track) => {
    const { status, error, ...result } = JSON.parse(core.UTF8ToString(core._ac_result(track.ctx)));
    const count = core._malloc(4);
    const points = core._ac_points(track.ctx, count);
    if (points) {
      const size = new Int32Array(core.wasmMemory.buffer, count, 1)[0];
      result.waveform = new Float32Array(core.wasmMemory.buffer, points, size).slice();
    }
    core._free(count);
    core._ac_close(track.ctx);
    clearInterval(track.timer);
    tracks.delete(id);
    post(
      status
        ? { type: "failed", id, code: ERRORS[status] ?? "failed", detail: error || undefined }
        : { type: "finished", id, result: result as Result }
    );
  };

  /** Called from library.js. */
  const host = {
    read(id: number, slot: number, pos: number, data: number, size: number) {
      const track = tracks.get(id)!;
      if (!track.file) {
        track.requests.push({ slot, data, size, filled: 0 });
        feed(id, track);
        return;
      }
      track.file
        .slice(pos, pos + size)
        .arrayBuffer()
        .then(
          (buffer) => {
            view(data, buffer.byteLength).set(new Uint8Array(buffer));
            answer(track, slot, buffer.byteLength);
          },
          () => answer(track, slot, -1)
        );
    },
    output(id: number, stream: number, data: number, size: number) {
      // Out of the shared memory: it cannot be transferred, or put in a Blob.
      const copy = view(data, size).slice() as Uint8Array<ArrayBuffer>;
      core._wasm_free(data);
      post({ type: "output", id, stream: STREAMS[stream], data: copy }, [copy.buffer]);
    },
    event(id: number, event: number) {
      const track = tracks.get(id)!;
      if (event === EVENT_OPENED) {
        const info = JSON.parse(core.UTF8ToString(core._ac_info(track.ctx))) as TrackInfo;
        post({ type: "opened", id, info });
      } else {
        finish(id, track);
      }
    },
  };

  const { default: createCore } = await import(/* @vite-ignore */ /* webpackIgnore: true */ coreURL);
  const core: CoreModule = await createCore({
    host,
    encoders,
    wasmMemory: createMemory(),
    locateFile: () => wasmURL,
    mainScriptUrlOrBlob: coreURL,
  });

  const open = (id: number, file?: Blob, raw?: RawFormat) => {
    const name = file instanceof File ? core.stringToNewUTF8(file.name) : 0;
    const format = raw ? core.stringToNewUTF8(raw.format) : 0;
    const ctx = core._wasm_open(
      id, file ? file.size : -1, file ? 1 : 0, name, format, raw?.sampleRate ?? 0, raw?.channels ?? 0
    );
    core._free(name);
    core._free(format);
    if (!ctx) {
      post({ type: "failed", id, code: "failed", detail: "out of memory" });
      return;
    }
    tracks.set(id, { ctx, file, requests: [], pulling: false, ended: false, failed: false, percent: -1 });
  };

  const run = (id: number, track: Track, options: RunOptions) => {
    const { output, loudnorm } = options;
    core._wasm_start(
      track.ctx, OUTPUTS[output], options.sampleRate ?? 0, options.bitRate ?? 160000, encoders,
      options.partSize ?? 0, options.waveform ?? 0, options.measure ? 1 : 0, options.features ? 1 : 0,
      options.maxSeconds ?? 0,
      loudnorm ? 1 : 0, loudnorm?.i ?? 0, loudnorm?.tp ?? 0, loudnorm?.lra ?? 0
    );
    track.timer = setInterval(() => {
      const percent = core._ac_progress(track.ctx);
      if (percent === track.percent) return;
      track.percent = percent;
      post({ type: "progress", id, percent });
    }, PROGRESS_MS);
  };

  return (message) => {
    if (message.type === "open") {
      open(message.id, message.file, message.raw);
      return;
    }
    // A message may cross with the end of its track.
    const track = tracks.get(message.id);
    if (!track) return;
    switch (message.type) {
      case "chunk":
        track.pulling = false;
        if (message.chunk) track.chunk = message.chunk;
        else track.ended = true;
        feed(message.id, track);
        break;
      case "chunk-failed":
        track.failed = true;
        feed(message.id, track);
        break;
      case "run":
        run(message.id, track, message.options);
        break;
      case "taken":
        core._ac_output_taken(track.ctx, STREAMS.indexOf(message.stream), message.size);
        break;
      case "cancel":
        core._ac_cancel(track.ctx);
        // The core waits for its requests, and no more chunks may come.
        if (!track.file) {
          track.ended = true;
          feed(message.id, track);
        }
        break;
    }
  };
};
