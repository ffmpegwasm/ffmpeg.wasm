import { Worker as ThreadWorker } from "node:worker_threads";
import { pathToFileURL } from "node:url";
import { FFmpeg as BaseFFmpeg } from "../classes.js";

export * from "../types.js";
export * from "../const.js";

class NodeWorker {
  onmessage: ((event: { data: unknown }) => void) | null = null;
  onerror: ((event: { error: unknown; message?: string; preventDefault(): void }) => void) | null = null;
  #worker: ThreadWorker;
  #terminated = false;

  constructor(url: URL) {
    this.#worker = new ThreadWorker(url);
    const fail = (error: unknown) => {
      this.#terminated = true;
      this.onerror?.({ error, message: error instanceof Error ? error.message : String(error), preventDefault() {} });
    };
    this.#worker.on("message", (data: unknown) => this.onmessage?.({ data }));
    this.#worker.on("error", fail);
    this.#worker.on("messageerror", fail);
    this.#worker.on("exit", (code) => {
      if (!this.#terminated && code !== 0) fail(new Error(`Worker exited with code ${code}`));
    });
  }

  postMessage(message: unknown, transfer: Transferable[] = []) {
    this.#worker.postMessage(message, transfer as never[]);
  }

  terminate() {
    this.#terminated = true;
    void this.#worker.terminate();
  }
}

export class FFmpeg extends BaseFFmpeg {
  protected createWorker(classWorkerURL?: string): Worker {
    const url = !classWorkerURL
      ? new URL("./worker.js", import.meta.url)
      : /^(file|https?|data):/i.test(classWorkerURL)
        ? new URL(classWorkerURL)
        : pathToFileURL(classWorkerURL);
    return new NodeWorker(url) as unknown as Worker;
  }
}
