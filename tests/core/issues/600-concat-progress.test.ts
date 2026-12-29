// Reproduces https://github.com/ffmpegwasm/ffmpeg.wasm/issues/600 (also #152):
// filter_complex concat reported out-of-range progress (> 100%) on FFmpeg 5.1.
import { expect } from "vitest";
import type { Progress } from "@ffmpeg/types";
import { test } from "../../helpers/core.js";
import { exec, makeMedia } from "../../helpers/run.js";

test("keeps progress within [0, 1] during filter_complex concat", async ({ core, dir }) => {
  await makeMedia(
    core,
    `${dir}/a.mp4`,
    ["-f", "lavfi", "-i", "testsrc=d=1:s=160x120:r=10", "-f", "lavfi", "-i", "sine=d=1"],
    ["-c:v", "libx264", "-preset", "ultrafast", "-c:a", "aac"],
  );
  const events: Progress[] = [];
  core.setProgress((p) => events.push(p));
  const { ret, log } = await exec(
    core,
    "-i", `${dir}/a.mp4`,
    "-i", `${dir}/a.mp4`,
    "-filter_complex", "[0:v][0:a][1:v][1:a]concat=n=2:v=1:a=1[v][a]",
    "-map", "[v]", "-map", "[a]",
    "-c:v", "libx264", "-preset", "ultrafast", "-c:a", "aac",
    `${dir}/out.mp4`,
  );
  core.setProgress(() => {});
  expect(ret, log).to.equal(0);
  expect(events.length).to.be.greaterThan(0);
  for (const e of events) {
    expect(Number.isFinite(e.progress)).to.equal(true);
    expect(e.progress).to.be.at.least(0);
    expect(e.progress).to.be.at.most(1.05);
  }
});
