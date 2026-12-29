import { spawnSync } from "node:child_process";
import { createHash } from "node:crypto";
import { readdirSync, readFileSync, statSync } from "node:fs";
import { basename, extname, join } from "node:path";
import { inject } from "vitest";
import type { FFmpegCoreModule } from "@ffmpeg/types";
import { createCore } from "../helpers/core.js";
import { exec } from "../helpers/run.js";

export interface FateResult {
  status: string;
  frames?: number;
  hash?: string;
}

export const suite = inject("suite");

const NOT_MEDIA = [".md5", ".sha1", ".sha256", ".txt", ".html", ".xml", ".json", ".lst", ".ffmeta", ".cfg", ".sub-ref", ".s16"];
const NOT_MEDIA_NAMES = new Set(["md5sum", "MD5SUM"]);

export const samples = readdirSync(suite, { recursive: true, encoding: "utf8" })
  .filter((sample) => statSync(join(suite, sample)).isFile())
  .filter((sample) => !NOT_MEDIA.includes(extname(sample).toLowerCase()))
  .filter((sample) => !NOT_MEDIA_NAMES.has(basename(sample)))
  .sort();

// Damaged streams whose error concealment differs between runs with frame threads.
const UNSTABLE_OUTPUT = [
  "aac/aac-sce-in-stereo.mp4",
  "ea-wve/networkBackbone-partial.wve",
  "h264-conformance/FM1_FT_E.264",
  "hevc/two_first_slice.mp4",
  "mov/empty_edit_5s.mp4",
  "mpeg2/mpeg2_field_encoding.ts",
  "mxf/C0023S01.mxf",
];

// The first video and audio stream, at most 5 s, hashed per frame.
const framemd5 = (input: string, output: string) => ["-i", input, "-map", "0:v:0?", "-map", "0:a:0?", "-t", "5", "-f", "framemd5", output];

function summarize(sample: string, out: string): FateResult {
  const frames = out.split("\n").filter((line) => line && !line.startsWith("#")).length;
  const hash = createHash("sha256").update(out).digest("hex").slice(0, 16);
  if (!frames) return { status: "error" };
  return UNSTABLE_OUTPUT.includes(sample) ? { status: "ok", frames } : { status: "ok", frames, hash };
}

async function decode(core: FFmpegCoreModule, sample: string): Promise<FateResult> {
  // keep the extension: FFmpeg guesses some formats from the file name
  const input = `/in${extname(sample)}`;
  core.FS.writeFile(input, readFileSync(join(suite, sample)));
  core.setTimeout(60000);
  const { ret } = await exec(core, ...framemd5(input, "/out"));
  const out = ret === 0 ? core.FS.readFile("/out", { encoding: "utf8" }) : "";
  [input, "/out"].filter((path) => core.FS.analyzePath(path).exists).forEach((path) => core.FS.unlink(path));
  return summarize(sample, out);
}

// Decodes samples with one core; a crash leaves it unusable, so the next
// sample gets a new one.
export function decoder() {
  const cores: { current?: FFmpegCoreModule } = {};
  return async (sample: string): Promise<FateResult> => {
    cores.current ??= await createCore();
    try {
      return await decode(cores.current, sample);
    } catch {
      delete cores.current;
      return { status: "crash" };
    }
  };
}

export function decodeNatively(sample: string): FateResult {
  const { status, stdout } = spawnSync("ffmpeg", ["-v", "error", ...framemd5(join(suite, sample), "-")], { maxBuffer: 1 << 26, timeout: 60000 });
  return status === 0 ? summarize(sample, stdout.toString()) : { status: "error" };
}
