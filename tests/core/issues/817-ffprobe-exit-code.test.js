// Reproduces https://github.com/ffmpegwasm/ffmpeg.wasm/issues/817: ffprobe returned -1 even when it succeeded.
import { expect } from "vitest";
import { test } from "../../helpers/core.js";
import { ffprobe, makeMedia } from "../../helpers/run.js";

test("ffprobe returns 0 on success when writing to -o", async ({ core, dir }) => {
  await makeMedia(core, `${dir}/in.avi`, ["-f", "lavfi", "-i", "color=s=160x120:d=1"]);
  const out = `${dir}/duration.txt`;
  const { ret, log } = await ffprobe(
    core,
    "-v", "error",
    "-show_entries", "format=duration",
    "-of", "default=noprint_wrappers=1:nokey=1",
    `${dir}/in.avi`,
    "-o", out,
  );
  expect(ret, log).to.equal(0);
  expect(Number(core.FS.readFile(out, { encoding: "utf8" }).trim())).to.be.closeTo(1, 0.1);
});
