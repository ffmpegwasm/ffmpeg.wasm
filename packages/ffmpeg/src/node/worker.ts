import "./globals.js";
import "../worker.js";
import { parentPort } from "node:worker_threads";
import { createRequire } from "node:module";
import { pathToFileURL } from "node:url";
import type { FFMessageEvent, FFMessageLoadConfig } from "../types.js";
import { FFMessageType } from "../const.js";

const scope = globalThis as unknown as { onmessage: (event: { data: unknown }) => void };

const toESM = (p: string) => p.replace(/([\\/])umd([\\/])(?!.*[\\/]umd[\\/])/, "$1esm$2");

const defaultCoreURL = () => {
  const umd = createRequire(import.meta.url).resolve("@ffmpeg/core");
  return pathToFileURL(toESM(umd)).href;
};

// Paths (including Windows ones) become file: URLs, which is what import()
// and emscripten expect (#438).
const toURL = (pathOrURL: string) =>
  /^(file|https?|data|blob):/i.test(pathOrURL) ? pathOrURL : pathToFileURL(pathOrURL).href;

parentPort!.on("message", (data: FFMessageEvent["data"]) => {
  if (data.type === FFMessageType.LOAD) {
    try {
      const { coreURL, wasmURL, ...config } = (data.data ?? {}) as FFMessageLoadConfig;
      const next = {
        ...data,
        data: {
          ...config,
          coreURL: coreURL ? toURL(coreURL) : defaultCoreURL(),
          ...(wasmURL && { wasmURL: toURL(wasmURL) }),
        },
      };
      scope.onmessage({ data: next });
    } catch (e) {
      parentPort!.postMessage({
        id: data.id,
        type: FFMessageType.ERROR,
        data: e instanceof Error ? e.toString() : String(e),
      });
    }
    return;
  }
  scope.onmessage({ data });
});
