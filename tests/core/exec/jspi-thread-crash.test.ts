// A crash/trap in any non-main green thread must reject exec() instead of
// leaving the main thread suspended forever in green_switch, and any later
// call on the aborted core must fail immediately rather than hanging.
import { assert, expect, inject } from "vitest";
import type { FFmpegCoreModule } from "@ffmpeg/types";
import { test, createCore } from "../../helpers/core.js";

interface DeviceOps {
  open?: () => void;
  close?: () => void;
  write?: (stream: unknown, buffer: unknown, offset: number, length: number) => number;
}

// Core internals only present on the JSPI build.
type JspiCore = FFmpegCoreModule & {
  greenAborted?: boolean;
  greenMain?: unknown;
  greenResume?: Set<unknown>;
  FS: FFmpegCoreModule["FS"] & {
    makedev: (ma: number, mi: number) => number;
    registerDevice: (dev: number, ops: DeviceOps) => void;
    mkdev: (path: string, dev: number) => void;
  };
};

// FFmpeg 9 runs its muxer on a non-main green thread. A custom FS device
// throws directly out of _fd_write (unlike TTY/logger, which converts errors
// to EIO), exercising _green_entry()'s catch path while main is suspended in
// green_switch().
function mountTrappingDevice(core: JspiCore, path: string, makeError: () => Error) {
  let threwOnWorker = false;
  const dev = core.FS.makedev(64, 0);
  core.FS.registerDevice(dev, {
    open() {},
    close() {},
    write(_stream: unknown, _buffer: unknown, _offset: number, length: number) {
      if (core.greenResume?.has(core.greenMain)) {
        threwOnWorker = true;
        throw makeError();
      }
      return length;
    },
  });
  core.FS.mkdev(path, dev);
  return () => threwOnWorker;
}

const RAWVIDEO_JOB = (out: string) => ["-f", "lavfi", "-i", "testsrc=s=160x120:d=1", "-f", "rawvideo", out];

test.runIf(inject("core") === "jspi")(
  "rejects exec() when a non-main green thread traps, and fails subsequent calls",
  async () => {
    const core = (await createCore()) as JspiCore;
    const threwOnWorker = mountTrappingDevice(
      core,
      "/trap.raw",
      () => new WebAssembly.RuntimeError("simulated green thread crash")
    );
    await expect(core.exec(...RAWVIDEO_JOB("/trap.raw"))).rejects.toThrow(
      /simulated green thread crash/
    );
    expect(threwOnWorker()).toBe(true);
    expect(core.greenAborted).toBe(true);
    expect(() => core.exec("-version")).toThrow(/aborted/);
  }
);

test.runIf(inject("core") === "jspi")(
  "wraps non-RuntimeError green-thread failures as RuntimeError",
  async () => {
    const core = (await createCore()) as JspiCore;
    const threwOnWorker = mountTrappingDevice(
      core,
      "/trap2.raw",
      () => new Error("plain error on worker thread")
    );
    const err = await Promise.resolve(core.exec(...RAWVIDEO_JOB("/trap2.raw"))).catch((e: unknown) => e);
    expect(threwOnWorker()).toBe(true);
    assert(err instanceof WebAssembly.RuntimeError);
    expect(err.message).toMatch(/plain error on worker thread/);
  }
);
