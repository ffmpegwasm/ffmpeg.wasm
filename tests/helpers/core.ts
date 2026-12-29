import { test as base, inject } from "vitest";
import type { FFmpegCoreModule, FFmpegCoreModuleFactory } from "@ffmpeg/types";

export type CoreName = "st" | "jspi" | "mt";

declare module "vitest" {
  export interface ProvidedContext {
    core: CoreName;
    suite: string;
  }
}

// st: @ffmpeg/core, jspi: its JSPI build, mt: @ffmpeg/core-mt
export const coreFile = (core: CoreName): string =>
  ({ st: "core/dist/esm/ffmpeg-core.js", jspi: "core/dist/esm/ffmpeg-core-jspi.js", mt: "core-mt/dist/esm/ffmpeg-core.js" })[core];

const path = (core: CoreName) => `../../packages/${coreFile(core)}`;

export async function createCore(options?: Partial<FFmpegCoreModule>): Promise<FFmpegCoreModule> {
  const { default: createFFmpegCore } = (await import(path(inject("core")))) as { default: FFmpegCoreModuleFactory };
  return createFFmpegCore(options);
}

export const test = base.extend<{ core: FFmpegCoreModule; dir: string }>({
  core: [async ({}, use) => use(await createCore()), { scope: "file" }],
  // different dir per test so tests can run in parallel
  dir: async ({ core }, use) => {
    const dir = `/${crypto.randomUUID()}`;
    core.FS.mkdir(dir);
    await use(dir);
  },
});

export const isMT = (): boolean => inject("core") === "mt";
