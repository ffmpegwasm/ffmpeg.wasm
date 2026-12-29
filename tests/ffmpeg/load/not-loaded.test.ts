import { expect } from "vitest";
import type { FFmpeg } from "@ffmpeg/ffmpeg";
import { test } from "../../helpers/ffmpeg.js";

const calls: Record<string, (f: FFmpeg) => Promise<unknown>> = {
  exec: (f) => f.exec(["-h"]),
  ffprobe: (f) => f.ffprobe(["-h"]),
  writeFile: (f) => f.writeFile("/a", "x"),
  readFile: (f) => f.readFile("/a"),
  deleteFile: (f) => f.deleteFile("/a"),
  rename: (f) => f.rename("/a", "/b"),
  createDir: (f) => f.createDir("/d"),
  listDir: (f) => f.listDir("/"),
  deleteDir: (f) => f.deleteDir("/d"),
};

test.for(Object.entries(calls))("%s() rejects before load()", async ([, call], { unloaded }) => {
  await expect(call(unloaded)).rejects.toThrow(/not loaded/);
});
