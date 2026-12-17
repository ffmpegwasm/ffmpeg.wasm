import { STREAMS, type FromWorker, type LoadOptions, type StreamName, type ToWorker } from "./protocol.js";
import { AudioCoreError, type RawFormat, type Result, type RunOptions, type TrackInfo } from "./types.js";

export { npyHeader } from "./npy.js";
export * from "./types.js";

export interface RunHandlers {
  signal?: AbortSignal;
  /** Whole percent, from 0 to 100. Not called when it cannot be known. */
  onProgress?: (percent: number) => void;
}

export interface Job {
  /**
   * The encoded audio. It has to be read: the core stops when a few megabytes
   * are waiting. Cancelling it cancels the job.
   */
  audio: ReadableStream<Uint8Array<ArrayBuffer>>;
  /**
   * Only with `features`: the rows, for after an npyHeader(). Has to be read at
   * the same time as the audio, for the same reason.
   */
  features?: ReadableStream<Uint8Array<ArrayBuffer>>;
  /** Settles once all audio has been produced. */
  result: Promise<Result>;
}

const MAX_ENCODERS = 4;

/**
 * Encoding is most of the work, and the other threads mostly wait for it. Two
 * encoders pay off even when they have to share two cores with everything else.
 */
const defaultEncoders = () => {
  const cores = navigator.hardwareConcurrency || 1;
  return cores < 2 ? 1 : Math.min(MAX_ENCODERS, Math.max(2, cores - 1));
};

type TrackMessage = Extract<FromWorker, { id: number }>;

/** One of a job's streams, filled from the worker's messages. */
class Output {
  readonly stream: ReadableStream<Uint8Array<ArrayBuffer>>;
  private readonly waiting: Uint8Array<ArrayBuffer>[] = [];
  private controller!: ReadableStreamDefaultController<Uint8Array<ArrayBuffer>>;
  private ended = false;
  private wake?: () => void;

  constructor(taken: (size: number) => void, cancel: () => void) {
    this.stream = new ReadableStream(
      {
        start: (controller) => {
          this.controller = controller;
        },
        pull: async (controller) => {
          if (!this.waiting.length && !this.ended) await new Promise<void>((resolve) => (this.wake = resolve));
          const chunk = this.waiting.shift();
          if (chunk) {
            // Before enqueue(), which may hand the buffer to someone else.
            taken(chunk.byteLength);
            controller.enqueue(chunk);
          }
          if (this.ended && !this.waiting.length) controller.close();
        },
        cancel,
      },
      { highWaterMark: 0 }
    );
  }

  add(chunk: Uint8Array<ArrayBuffer>): void {
    this.waiting.push(chunk);
    this.wake?.();
  }

  end(): void {
    this.ended = true;
    this.wake?.();
  }

  fail(error: unknown): void {
    this.controller.error(error);
  }
}

/** An opened file. It is used up by run(), or else has to be closed. */
export class Track {
  /** @internal */
  constructor(
    readonly info: TrackInfo,
    private readonly id: number,
    private readonly post: (message: ToWorker) => void,
    private readonly listen: (listener: (message: TrackMessage) => void) => void
  ) {}

  /** Gives up, also while running. */
  close(): void {
    this.post({ type: "cancel", id: this.id });
  }

  run(options: RunOptions, { signal, onProgress }: RunHandlers = {}): Job {
    const outputs = Object.fromEntries(
      STREAMS.map((stream) => {
        const taken = (size: number) => this.post({ type: "taken", id: this.id, stream, size });
        return [stream, new Output(taken, () => this.close())];
      })
    ) as Record<StreamName, Output>;

    const abort = () => this.close();
    const result = new Promise<Result>((resolve, reject) => {
      this.listen((message) => {
        switch (message.type) {
          case "output":
            outputs[message.stream].add(message.data);
            break;
          case "progress":
            if (message.percent >= 0) onProgress?.(message.percent);
            break;
          case "finished":
            signal?.removeEventListener("abort", abort);
            for (const output of Object.values(outputs)) output.end();
            onProgress?.(100);
            resolve(message.result);
            break;
          case "failed": {
            signal?.removeEventListener("abort", abort);
            const error = signal?.aborted ? signal.reason : new AudioCoreError(message.code, message.detail);
            for (const output of Object.values(outputs)) output.fail(error);
            reject(error);
            break;
          }
        }
      });
    });
    // Whoever reads only the audio gets the error from there.
    result.catch(() => {});

    if (signal?.aborted) this.close();
    else signal?.addEventListener("abort", abort, { once: true });
    this.post({ type: "run", id: this.id, options });
    return {
      audio: outputs.audio.stream,
      features: options.features ? outputs.features.stream : undefined,
      result,
    };
  }
}

export interface CoreOptions {
  /** Where audio-core.js and audio-core.wasm are, if not beside this module. */
  coreURL?: string;
  wasmURL?: string;
  /** AAC encoder threads. Defaults to what the device has cores for, up to 4. */
  encoders?: number;
}

export class AudioCore {
  private nextId = 1;
  private readonly listeners = new Map<number, (message: TrackMessage) => void>();
  private running = true;

  private constructor(private readonly worker: Worker) {
    // Nothing but a crash gets here, such as running out of memory.
    worker.addEventListener("error", (event) => {
      const listeners = [...this.listeners];
      this.terminate();
      for (const [id, listener] of listeners) listener({ type: "failed", id, code: "failed", detail: event.message });
    });
    worker.addEventListener("message", ({ data }: MessageEvent<FromWorker>) => {
      if (!("id" in data)) return;
      const listener = this.listeners.get(data.id);
      if (data.type === "finished" || data.type === "failed") this.listeners.delete(data.id);
      listener?.(data);
    });
  }

  /** False after terminate() or a crash. Load another one then. */
  get alive(): boolean {
    return this.running;
  }

  /** Needs a page that is cross-origin isolated, for SharedArrayBuffer. */
  static async load({ coreURL, wasmURL, encoders }: CoreOptions = {}): Promise<AudioCore> {
    if (!globalThis.crossOriginIsolated) {
      throw new Error("audio-core needs SharedArrayBuffer: serve the page with COOP and COEP headers");
    }
    const worker = new Worker(new URL("./worker.js", import.meta.url), { type: "module", name: "audio-core" });
    // Written so that bundlers see the files and ship them.
    const core = coreURL ? new URL(coreURL, location.href) : new URL("./audio-core.js", import.meta.url);
    const wasm = wasmURL ? new URL(wasmURL, location.href) : new URL("./audio-core.wasm", import.meta.url);
    const options: LoadOptions = { coreURL: core.href, wasmURL: wasm.href, encoders: encoders ?? defaultEncoders() };
    try {
      await new Promise<void>((resolve, reject) => {
        worker.addEventListener("message", ({ data }: MessageEvent<FromWorker>) => {
          if (data.type === "loaded") resolve();
          if (data.type === "load-failed") reject(new Error(data.message));
        });
        worker.addEventListener("error", (event) => reject(new Error(event.message || "the worker did not start")));
        worker.postMessage({ type: "load", ...options } satisfies ToWorker);
      });
    } catch (error) {
      worker.terminate();
      throw error;
    }
    return new AudioCore(worker);
  }

  /**
   * Reads as much as it takes to know the format. A File or Blob can be of
   * any format; a stream only of one that can be read front to back.
   */
  open(input: Blob | ReadableStream<Uint8Array>, raw?: RawFormat): Promise<Track> {
    if (!this.running) return Promise.reject(new AudioCoreError("failed", "the core is not running"));
    const id = this.nextId++;
    const post = (message: ToWorker) => this.worker.postMessage(message);
    const reader = input instanceof Blob ? undefined : input.getReader();

    const pull = () =>
      reader?.read().then(
        // Copied, not transferred: the chunk belongs to whoever made it.
        ({ value }) => post({ type: "chunk", id, chunk: value ?? null }),
        () => post({ type: "chunk-failed", id })
      );

    return new Promise((resolve, reject) => {
      let listener = (message: TrackMessage) => {
        if (message.type === "opened") {
          resolve(new Track(message.info, id, post, (next) => (listener = next)));
        } else if (message.type === "failed") {
          reject(new AudioCoreError(message.code, message.detail));
        }
      };
      this.listeners.set(id, (message) => {
        if (message.type === "pull") pull();
        else listener(message);
        if (message.type === "finished" || message.type === "failed") reader?.cancel().catch(() => {});
      });
      post({ type: "open", id, file: input instanceof Blob ? input : undefined, raw });
    });
  }

  /** Stops everything at once. Jobs that are running do not settle. */
  terminate(): void {
    this.running = false;
    this.worker.terminate();
    this.listeners.clear();
  }
}
