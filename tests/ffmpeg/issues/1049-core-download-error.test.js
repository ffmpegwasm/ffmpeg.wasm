// Reproduces https://github.com/ffmpegwasm/ffmpeg.wasm/issues/1049:
// in a classic worker (the UMD bundle), a core that fails to download was
// hidden behind the module-worker import() fallback, so load() rejected
// with an import error instead of the download failure.
import { expect, test } from "vitest";

const script = (src) =>
  new Promise((resolve, reject) => {
    const el = Object.assign(document.createElement("script"), { src, onload: resolve, onerror: reject });
    document.head.append(el);
  });

test("rejects with the download failure when the core cannot be fetched", async () => {
  await script("/packages/ffmpeg/dist/umd/ffmpeg.js");
  const ffmpeg = new window.FFmpegWASM.FFmpeg();
  const loading = ffmpeg.load({ coreURL: `${location.origin}/__test/status/500` });
  await expect(loading).rejects.toThrow(/importScripts.*failed to load/);
  expect(ffmpeg.loaded).to.equal(false);
  ffmpeg.terminate();
});
