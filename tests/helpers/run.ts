import type { FFmpegCoreModule, Log } from "@ffmpeg/types";

export interface RunResult {
  ret: number;
  logs: Log[];
  log: string;
}

export interface ProbeStream {
  codec_type?: string;
  codec_name?: string;
  width?: number;
  height?: number;
  channels?: number;
  sample_rate?: string;
  duration?: string;
  nb_frames?: string;
  tags?: Record<string, string>;
  [key: string]: unknown;
}

export interface ProbeResult {
  format: {
    format_name?: string;
    duration?: string;
    size?: string;
    tags?: Record<string, string>;
    [key: string]: unknown;
  };
  streams: ProbeStream[];
}

// exec() and ffprobe() resolve to the exit code: the JSPI core returns
// Promises, the others numbers.
async function logged(core: FFmpegCoreModule, method: "exec" | "ffprobe", args: string[]): Promise<RunResult> {
  const logs: Log[] = [];
  core.setLogger((entry) => logs.push(entry));
  const ret = await core[method](...args);
  core.reset();
  core.setLogger(() => {});
  return { ret, logs, log: logs.map((l) => l.message).join("\n") };
}

export const exec = (core: FFmpegCoreModule, ...args: string[]): Promise<RunResult> => logged(core, "exec", args);
export const ffprobe = (core: FFmpegCoreModule, ...args: string[]): Promise<RunResult> => logged(core, "ffprobe", args);

export async function makeMedia(
  core: FFmpegCoreModule,
  path: string,
  input: string[],
  output: string[] = []
): Promise<Uint8Array> {
  const { ret, log } = await exec(core, ...input, ...output, path);
  if (ret !== 0) throw new Error(`makeMedia ${path} failed (${ret}):\n${log}`);
  return core.FS.readFile(path);
}

export async function probe(core: FFmpegCoreModule, path: string): Promise<ProbeResult> {
  const out = `${path}.json`;
  const { log } = await ffprobe(core, "-v", "error", "-print_format", "json", "-show_format", "-show_streams", path, "-o", out);
  if (!core.FS.analyzePath(out).exists) throw new Error(`ffprobe ${path} failed:\n${log}`);
  return JSON.parse(core.FS.readFile(out, { encoding: "utf8" })) as ProbeResult;
}

// fn(0) ... fn(n - 1), one after another: a core runs one command at a time.
export async function times<T>(n: number, fn: (i: number) => Promise<T> | T): Promise<T[]> {
  const results: T[] = [];
  for (let i = 0; i < n; i++) results.push(await fn(i));
  return results;
}
