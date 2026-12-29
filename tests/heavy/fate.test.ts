// Decodes every sample of FFmpeg's FATE suite and compares the result with
// tests/heavy/baseline/fate.tsv (plus MT-only overrides in fate-mt.tsv).
import { readFileSync } from "node:fs";
import { expect, inject, test } from "vitest";
import { decoder, samples, type FateResult } from "./fate.js";

const parseTSV = (path: string) => {
  const map = new Map<string, FateResult>();
  for (const line of readFileSync(new URL(path, import.meta.url), "utf8").split("\n")) {
    if (!line) continue;
    const [name, status, frames, hash] = line.split("\t");
    const entry: FateResult = { status };
    if (frames) entry.frames = Number(frames);
    if (hash) entry.hash = hash;
    map.set(name, entry);
  }
  return map;
};

const baseline = parseTSV("./baseline/fate.tsv");
if (inject("core") === "mt") {
  for (const [name, entry] of parseTSV("./baseline/fate-mt.tsv")) {
    baseline.set(name, entry);
  }
}

const decode = decoder();

// Compare every sample pinned in fate.tsv; newly added upstream FATE rsync
// files shouldn't break CI until the baseline is intentionally refreshed.
const pinnedSamples = samples.filter((sample) => baseline.has(sample));

test.for(pinnedSamples)("%s", async (sample) => {
  const result = await decode(sample);
  expect(result).toEqual(baseline.get(sample));
});
