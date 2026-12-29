// Reproduces https://github.com/ffmpegwasm/ffmpeg.wasm/issues/563 (also #292,
// #665): after a trap such as "memory access out of bounds", the instance kept
// running commands on corrupt memory. No known command traps the current core,
// so a stand-in worker answers the command with a trap.
import { expect } from "vitest";
import { test } from "../../helpers/ffmpeg.js";

const trappingWorker = (payload: string) => URL.createObjectURL(new Blob([`
  self.onmessage = ({ data: { id, type } }) =>
    postMessage(type === "LOAD"
      ? { id, type, data: true }
      : { id, type: "ERROR", data: ${payload} });
`], { type: "text/javascript" }));

test("a trap unloads the instance (Error object)", async ({ unloaded }) => {
  await unloaded.load({ classWorkerURL: trappingWorker('new Error("RuntimeError: memory access out of bounds")') });
  const running = unloaded.exec(["-version"]);
  await expect(running).rejects.toBeInstanceOf(Error);
  await expect(running).rejects.toThrow(/RuntimeError/);
  expect(unloaded.loaded).toBe(false);
  const listing = unloaded.listDir("/");
  await expect(listing).rejects.toThrow(/not loaded/);
});

test("a trap unloads the instance (string error)", async ({ unloaded }) => {
  await unloaded.load({ classWorkerURL: trappingWorker('"RuntimeError: memory access out of bounds"') });
  const running = unloaded.exec(["-version"]);
  await expect(running).rejects.toBeInstanceOf(Error);
  await expect(running).rejects.toThrow(/RuntimeError/);
  expect(unloaded.loaded).toBe(false);
  const listing = unloaded.listDir("/");
  await expect(listing).rejects.toThrow(/not loaded/);
});
