import { createEngine, type Engine } from "./engine.js";
import type { FromWorker, ToWorker } from "./protocol.js";

const post = (message: FromWorker, transfer: Transferable[] = []) => self.postMessage(message, { transfer });

let engine: Engine | undefined;

self.onmessage = ({ data: message }: MessageEvent<ToWorker>) => {
  if (message.type !== "load") {
    engine?.(message);
    return;
  }
  createEngine(message, post).then(
    (created) => {
      engine = created;
      post({ type: "loaded" });
    },
    (error) => post({ type: "load-failed", message: String(error) })
  );
};
