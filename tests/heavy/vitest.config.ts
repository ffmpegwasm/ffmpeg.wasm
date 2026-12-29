import { defineConfig } from "vitest/config";
import type { CoreName } from "../helpers/core.js";

// FFmpeg's FATE samples and benchmarks, with @ffmpeg/core in Node.js like the
// core tests. Too slow for `pnpm test`: run with `pnpm test:heavy` and `pnpm bench`.
const heavy = (name: CoreName) => ({
  test: {
    name: `heavy-${name}`,
    root: import.meta.dirname,
    include: ["*.test.ts"],
    globalSetup: ["setup.ts"],
    provide: { core: name },
  },
});

// The JSPI build (Node.js 24+) runs the same code as the Asyncify one, so its
// output must match @ffmpeg/core's baseline.
const jspi = typeof (WebAssembly as { Suspending?: unknown }).Suspending === "function";

export default defineConfig({
  test: {
    testTimeout: 120000,
    projects: [heavy("st"), heavy("mt"), ...(jspi ? [heavy("jspi")] : [])],
  },
});
