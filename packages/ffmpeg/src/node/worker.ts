import "./globals.js";
import "../worker.js";
import { parentPort } from "node:worker_threads";
import { pathToFileURL } from "node:url";
import type { FFMessageEvent, FFMessageLoadConfig } from "../types.js";

const scope = globalThis as unknown as { onmessage: (event: { data: unknown }) => void };

const defaultCoreURL = () => import.meta.resolve("@ffmpeg/core");

// Paths (including Windows ones) become file: URLs, which is what import()
// and emscripten expect (#438).
const toURL = (pathOrURL: string) =>
  /^(file|https?|data|blob):/i.test(pathOrURL) ? pathOrURL : pathToFileURL(pathOrURL).href;

parentPort!.on("message", (data: FFMessageEvent["data"]) => {
  if (data.type === "LOAD") {
    const { coreURL, wasmURL, ...config } = (data.data ?? {}) as FFMessageLoadConfig;
    data.data = {
      ...config,
      coreURL: coreURL ? toURL(coreURL) : defaultCoreURL(),
      ...(wasmURL && { wasmURL: toURL(wasmURL) }),
    };
  }
  scope.onmessage({ data });
});
