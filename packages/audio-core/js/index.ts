import { STREAMS, type FromWorker, type LoadOptions, type StreamName, type ToWorker } from "./protocol.js";
import { sniff, SNIFF_BYTES } from "./sniff.js";
import { AudioCoreError, type OpenOptions, type RawFormat, type Result, type RunOptions, type TrackInfo } from "./types.js";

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

const concat = (chunks: Uint8Array[]) => {
  const all = new Uint8Array(chunks.reduce((size, chunk) => size + chunk.length, 0));
  chunks.reduce((pos, chunk) => (all.set(chunk, pos), pos + chunk.length), 0);
  return all;
};

/**
 * The reader of a stream that is opened, with what was read ahead put back in
 * front. It can keep what it reads, to read all of it again from a Blob.
 */
class StreamInput {
  private readonly ahead: Uint8Array[] = [];
  private ended = false;
  /** Reads go one at a time, so that every chunk is kept in order. */
  private last: Promise<unknown> = Promise.resolve();
  private kept?: Uint8Array[];
  private keptSize = 0;
  private limit = 0;

  constructor(private readonly reader: ReadableStreamDefaultReader<Uint8Array>) {}

  /** Reads ahead until the first bytes tell, or cannot. */
  async sniff(): Promise<"stream" | "held" | "seek"> {
    for (let size = 0; ; ) {
      const chunk = await this.take();
      if (chunk) {
        this.ahead.push(chunk);
        size += chunk.length;
      }
      const verdict = sniff(concat(this.ahead), this.ended);
      if (verdict !== "more") return verdict;
      if (size >= SNIFF_BYTES) return "stream";
    }
  }

  /**
   * Reads all of a stream that nothing was read from yet. Past limit bytes,
   * gives up and puts back what it read.
   */
  async readAll(limit: number): Promise<Blob | undefined> {
    let size = this.ahead.reduce((sum, chunk) => sum + chunk.length, 0);
    while (size <= limit) {
      const chunk = await this.take();
      if (!chunk) return new Blob(this.ahead as Uint8Array<ArrayBuffer>[]);
      this.ahead.push(chunk);
      size += chunk.length;
    }
    return undefined;
  }

  /** Keeps what is read from now on, while it is no more than limit bytes. */
  keep(limit: number): void {
    this.kept = [];
    this.keptSize = 0;
    this.limit = limit;
  }

  /** Lets go of what was kept. */
  forget(): void {
    this.kept = undefined;
  }

  /** Has kept everything that was read. */
  get whole(): boolean {
    return this.kept !== undefined;
  }

  /** The next chunk, or null at the end. */
  read(): Promise<Uint8Array | null> {
    const next = this.last.then(async () => {
      const chunk = this.ahead.shift() ?? (await this.take());
      if (chunk && this.kept) {
        this.kept.push(chunk);
        this.keptSize += chunk.length;
        if (this.keptSize > this.limit) this.forget();
      }
      return chunk;
    });
    this.last = next.catch(() => {});
    return next;
  }

  /** The whole file: what was kept, and the rest of the stream. */
  async collect(): Promise<Blob> {
    while (this.kept && (await this.read()) !== null);
    if (!this.kept) throw new AudioCoreError("needs-seek", `longer than the ${this.limit} bytes it may buffer`);
    return new Blob(this.kept as Uint8Array<ArrayBuffer>[]);
  }

  cancel(): void {
    this.reader.cancel().catch(() => {});
  }

  private async take(): Promise<Uint8Array | null> {
    if (this.ended) return null;
    try {
      const { value, done } = await this.reader.read();
      this.ended = done;
      return value ?? null;
    } catch (error) {
      throw new AudioCoreError("read-failed", String(error));
    }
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
   * any format; a stream only of one that can be read front to back, unless
   * `buffer` lets it be read into memory first.
   */
  open(input: Blob | ReadableStream<Uint8Array>, raw?: RawFormat, { buffer }: OpenOptions = {}): Promise<Track> {
    if (input instanceof Blob) return this.start(raw, input);
    return this.openStream(new StreamInput(input.getReader()), raw, buffer === true ? Infinity : buffer || 0);
  }

  private async openStream(input: StreamInput, raw: RawFormat | undefined, limit: number): Promise<Track> {
    try {
      // Headerless PCM is never in the way.
      const verdict = raw ? "stream" : await input.sniff();
      // Audio before its index. When the core can go back over it, it may still
      // miss some, so it is buffered if it may be.
      if (verdict !== "stream" && limit) {
        const file = await input.readAll(limit);
        if (file) return await this.start(raw, file);
      }
      if (verdict === "seek") {
        throw new AudioCoreError("needs-seek", limit ? `longer than the ${limit} bytes it may buffer` : "an MP4 with its index after the audio");
      }
      if (limit) input.keep(limit);
      try {
        return await this.start(raw, undefined, input);
      } catch (error) {
        // Some demuxers give up on a stream as soon as they see they cannot go on.
        if (!(error instanceof AudioCoreError && error.code === "needs-seek" && input.whole)) throw error;
        return await this.start(raw, await input.collect());
      }
    } catch (error) {
      input.cancel();
      throw error;
    }
  }

  /** Opens a file, or the input of a stream. */
  private start(raw: RawFormat | undefined, file?: Blob, input?: StreamInput): Promise<Track> {
    if (!this.running) return Promise.reject(new AudioCoreError("failed", "the core is not running"));
    const id = this.nextId++;
    const post = (message: ToWorker) => this.worker.postMessage(message);
    let opened = false;

    return new Promise((resolve, reject) => {
      let listener = (message: TrackMessage) => {
        if (message.type === "opened") {
          opened = true;
          input?.forget();
          resolve(new Track(message.info, id, post, (next) => (listener = next)));
        } else if (message.type === "failed") {
          reject(new AudioCoreError(message.code, message.detail));
        }
      };
      this.listeners.set(id, (message) => {
        if (message.type === "pull") {
          input?.read().then(
            // Copied, not transferred: the chunk belongs to whoever made it.
            (chunk) => post({ type: "chunk", id, chunk }),
            () => post({ type: "chunk-failed", id })
          );
        } else {
          listener(message);
        }
        // Until it opens, the stream is up to openStream().
        if (opened && (message.type === "finished" || message.type === "failed")) input?.cancel();
      });
      post({ type: "open", id, file, raw });
    });
  }

  /** Stops everything at once. Jobs that are running do not settle. */
  terminate(): void {
    this.running = false;
    this.worker.terminate();
    this.listeners.clear();
  }
}
