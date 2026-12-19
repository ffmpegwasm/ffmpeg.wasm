// Reproduces https://github.com/ffmpegwasm/ffmpeg.wasm/issues/611:
// core JS declared `function setTimeout(...)`, shadowing global setTimeout.
import { readFileSync } from "node:fs";
import { expect, inject, test } from "vitest";
import { coreFile } from "../../helpers/core.js";

test("core JS bundle does not shadow global setTimeout", () => {
  const path = new URL(`../../../packages/${coreFile(inject("core"))}`, import.meta.url);
  const src = readFileSync(path, "utf8");
  expect(src).to.not.match(/\bfunction setTimeout\(/);
});
