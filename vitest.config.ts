import { defineConfig } from "vitest/config";
import { playwright } from "@vitest/browser-playwright";
import { testRoutes } from "./tests/helpers/routes.js";
import type { CoreName } from "./tests/helpers/core.js";

// @ffmpeg/core runs in Node.js, where exec() may block the main thread.
const core = (name: CoreName) => ({
  test: { name: `core-${name}`, include: ["tests/core/**/*.test.ts"], provide: { core: name } },
});

// The JSPI build of @ffmpeg/core needs WebAssembly.Suspending: Node.js 24+.
const jspi = typeof (WebAssembly as { Suspending?: unknown }).Suspending === "function";

// @ffmpeg/ffmpeg and @ffmpeg/util run in Chromium. The multi-threaded core
// needs SharedArrayBuffer, so a cross-origin isolated page; the
// single-threaded ones must work without one.
const ISOLATED = {
  "Cross-Origin-Opener-Policy": "same-origin",
  "Cross-Origin-Embedder-Policy": "require-corp",
};

const node = {
  test: { name: "node", include: ["tests/node/**/*.test.ts"] },
};

const browser = (name: CoreName) => ({
  plugins: [testRoutes()],
  server: { headers: name === "mt" ? ISOLATED : {} },
  optimizeDeps: { exclude: ["@ffmpeg/ffmpeg", "@ffmpeg/util"] },
  test: {
    name: `browser-${name}`,
    include: ["tests/ffmpeg/**/*.test.ts", ...(name === "st" ? ["tests/util/**/*.test.ts"] : [])],
    provide: { core: name },
    browser: {
      enabled: true,
      headless: true,
      provider: playwright(),
      instances: [{ browser: "chromium" as const }],
      screenshotFailures: false,
    },
  },
});

export default defineConfig({
  test: {
    testTimeout: 60000,
    hookTimeout: 60000,
    projects: [core("st"), core("mt"), ...(jspi ? [core("jspi")] : []), node, browser("st"), browser("jspi"), browser("mt")],
  },
});
