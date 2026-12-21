// Reproduces https://github.com/ffmpegwasm/ffmpeg.wasm/issues/814: AV1 decoding failed without libdav1d.
import { readFileSync } from "node:fs";
import { expect } from "vitest";
import { test } from "../../helpers/core.js";
import { exec } from "../../helpers/run.js";

const av1Fixture = readFileSync(new URL("../../fixtures/av1.webm", import.meta.url));

test("decodes AV1 video to a thumbnail image", async ({ core, dir }) => {
  core.FS.writeFile(`${dir}/av1.webm`, av1Fixture);
  const { ret, log } = await exec(
    core,
    "-i", `${dir}/av1.webm`,
    "-frames:v", "1",
    "-vf", "scale=400:-1:flags=bilinear",
    `${dir}/thumb.jpg`,
  );
  expect(ret, log).to.equal(0);
  expect(core.FS.readFile(`${dir}/thumb.jpg`).byteLength).to.be.greaterThan(0);
});
