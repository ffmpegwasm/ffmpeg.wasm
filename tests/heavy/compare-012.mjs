// Same-runner apples-to-apples benchmark: published @ffmpeg/core@0.12.10
// (FFmpeg 5.1.4, Emscripten 3.x) vs this branch's 9.0.2 ST Asyncify, ST JSPI,
// and MT cores. Uses fresh core instances per iteration to avoid #870 reuse
// inflation.
import { appendFileSync, mkdirSync, readFileSync, writeFileSync } from "node:fs";
import { basename, join, resolve } from "node:path";
import { performance } from "node:perf_hooks";
import { gzipSync } from "node:zlib";

// @ffmpeg/core@0.12.10 targets browser/worker globals only.
if (!globalThis.self) globalThis.self = { location: { href: "file:///" } };

const SUITE = process.env.FATE_SUITE ?? resolve(".cache/fate-suite");
const OLD_DIR = process.env.CORE_012_DIR ?? "/tmp/core-012/node_modules";
const RUNS = Number(process.env.BENCH_RUNS ?? 5);
const OUT_JSON = resolve("tests/heavy/results/compare-012.json");

const H264_1080P = "h264/h264refframeregression.mp4";
const VP9_480P = "vp9-test-vectors/vp90-2-15-segkey_adpq.webm";
const HEVC = "hevc/food.hevc";
const WAV = "audio-reference/luckynight_2ch_44kHz_s16.wav";

const SAMPLES = Object.fromEntries(
  [H264_1080P, VP9_480P, HEVC, WAV].map((rel) => [rel, new Uint8Array(readFileSync(join(SUITE, rel)))])
);

const JOBS = [
  ["decode h264 1080p", H264_1080P, ["-f", "null", "-"]],
  ["decode vp9 480p", VP9_480P, ["-f", "null", "-"]],
  ["decode hevc", HEVC, ["-f", "null", "-"]],
  ["scale 1080p to 480p", H264_1080P, ["-vf", "scale=854:480", "-f", "null", "-"]],
  ["remux mp4 to mkv", H264_1080P, ["-c", "copy", "-f", "matroska", "/out"]],
  ["x264 veryfast 720p", H264_1080P, ["-t", "2", "-vf", "scale=1280:720", "-c:v", "libx264", "-preset", "veryfast", "-an", "-f", "mp4", "/out"]],
  ["vp9 realtime 480p", VP9_480P, ["-c:v", "libvpx-vp9", "-deadline", "realtime", "-cpu-used", "8", "-f", "webm", "/out"]],
  ["gif 1s palette 320p", H264_1080P, ["-t", "1", "-vf", "fps=10,scale=320:-1:flags=lanczos,split[s0][s1];[s0]palettegen[p];[s1][p]paletteuse", "-f", "gif", "/out"]],
  ["aac encode", WAV, ["-c:a", "aac", "-f", "ipod", "/out"]],
  ["mp3 encode", WAV, ["-f", "mp3", "/out"]],
  ["opus encode", WAV, ["-c:a", "libopus", "-f", "ogg", "/out"]],
];

const CORES = [
  ["0.12.10-st", join(OLD_DIR, "@ffmpeg/core/dist/esm/ffmpeg-core.js")],
  ["0.13-st-asyncify", resolve("packages/core/dist/esm/ffmpeg-core.js")],
  ["0.13-st-jspi", resolve("packages/core/dist/esm/ffmpeg-core-jspi.js")],
  ["0.13-mt", resolve("packages/core-mt/dist/esm/ffmpeg-core.js")],
];

const median = (arr) => {
  const s = [...arr].sort((a, b) => a - b);
  return s[Math.floor(s.length / 2)];
};

const sizeInfo = (jsPath) => {
  const wasm = readFileSync(jsPath.replace(/\.js$/, ".wasm"));
  return { raw: wasm.length, gzip: gzipSync(wasm, { level: 9 }).length };
};

const mb = (b) => `${(b / 1024 / 1024).toFixed(2)} MB`;
const ratio = (base, next) => (base && next ? `${(base / next).toFixed(2)}×` : "—");
const fmtMs = (row) => (row?.error ? `ERR` : row ? `${row.median.toFixed(1)} ms` : "—");

const sizes = {};
const versions = {};
const results = {};

// Also record @ffmpeg/core-mt@0.12.10 size even though it requires browser Worker (not Node).
try {
  sizes["0.12.10-mt"] = sizeInfo(join(OLD_DIR, "@ffmpeg/core-mt/dist/esm/ffmpeg-core.js"));
} catch {
  // optional
}

for (const [label, jsPath] of CORES) {
  const wasmBytes = readFileSync(jsPath.replace(/\.js$/, ".wasm"));
  sizes[label] = sizeInfo(jsPath);
  const { default: createCore } = await import(`file://${jsPath}`);

  try {
    const vc = await createCore({ wasmBinary: wasmBytes });
    const logs = [];
    vc.setLogger(({ message }) => logs.push(message));
    await vc.exec("-version");
    versions[label] = (logs[0] || "").split(" Copyright")[0];
    try { vc.PThread?.terminateAllThreads?.(); } catch {}
  } catch (e) {
    versions[label] = `load error: ${e?.message || e}`;
  }

  console.log(`\n=== ${label} (${versions[label]}, ${mb(sizes[label].raw)} raw / ${mb(sizes[label].gzip)} gz, n=${RUNS}) ===`);
  results[label] = {};

  for (const [jobName, sampleRel, args] of JOBS) {
    const sampleName = `/${basename(sampleRel)}`;
    const fullArgs = ["-i", sampleName, ...args];
    const times = [];
    let error = null;
    for (let i = 0; i < RUNS; i++) {
      let c;
      try {
        c = await createCore({ wasmBinary: wasmBytes });
        c.FS.writeFile(sampleName, SAMPLES[sampleRel]);
        const t0 = performance.now();
        const ret = await c.exec(...fullArgs);
        const dt = performance.now() - t0;
        if (ret !== 0) throw new Error(`ret=${ret}`);
        times.push(dt);
      } catch (e) {
        error = String(e?.message || e).split("\n")[0];
        break;
      } finally {
        try { c?.PThread?.terminateAllThreads?.(); } catch {}
      }
    }
    if (error) {
      results[label][jobName] = { error, times };
      console.log(`  ${jobName.padEnd(22)} ERR: ${error}`);
    } else {
      const med = median(times);
      const lo = Math.min(...times);
      const hi = Math.max(...times);
      const spreadPct = med > 0 ? ((hi - lo) / med) * 100 : 0;
      results[label][jobName] = { median: med, min: lo, max: hi, spreadPct, times };
      console.log(`  ${jobName.padEnd(22)} ${med.toFixed(1).padStart(7)} ms  [${lo.toFixed(1)}–${hi.toFixed(1)}, ±${(spreadPct / 2).toFixed(1)}%]`);
    }
  }
}

// Compute Markdown report for logs + GitHub Actions Step Summary.
const lines = [];
lines.push(`## Same-runner benchmark: \`@ffmpeg/core@0.12.10\` vs \`0.13\` (\`n=${RUNS}\` fresh instances, Node ${process.version})`);
lines.push("");
lines.push("### WASM Sizes");
lines.push("| Core | Version | Raw | Gzip (lvl 9) | Raw vs `0.12.10-st` |");
lines.push("|---|---|---:|---:|---:|");
const baseRaw = sizes["0.12.10-st"]?.raw;
for (const key of ["0.12.10-st", "0.12.10-mt", "0.13-st-asyncify", "0.13-st-jspi", "0.13-mt"]) {
  if (!sizes[key]) continue;
  const delta = baseRaw && key !== "0.12.10-st" ? `${(((sizes[key].raw - baseRaw) / baseRaw) * 100).toFixed(1)}%` : "—";
  lines.push(`| \`${key}\` | ${versions[key] || "*(browser Worker only)*"} | ${mb(sizes[key].raw)} | ${mb(sizes[key].gzip)} | ${delta} |`);
}
lines.push("");
lines.push("### Median Wall Time (`>1×` = faster)");
lines.push("| Job | `0.12.10-st` | `0.13-async` | `0.13-jspi` | `0.13-mt` | `jspi / 0.12` | `jspi / async` | `mt / 0.12` |");
lines.push("|---|---:|---:|---:|---:|---:|---:|---:|");
for (const [jobName] of JOBS) {
  const o = results["0.12.10-st"]?.[jobName];
  const a = results["0.13-st-asyncify"]?.[jobName];
  const j = results["0.13-st-jspi"]?.[jobName];
  const m = results["0.13-mt"]?.[jobName];
  lines.push(`| ${jobName} | ${fmtMs(o)} | ${fmtMs(a)} | ${fmtMs(j)} | ${fmtMs(m)} | ${ratio(o?.median, j?.median)} | ${ratio(a?.median, j?.median)} | ${ratio(o?.median, m?.median)} |`);
}
const md = lines.join("\n") + "\n";
console.log("\n" + md);

mkdirSync(resolve("tests/heavy/results"), { recursive: true });
writeFileSync(OUT_JSON, JSON.stringify({ node: process.version, runs: RUNS, sizes, versions, results }, null, 2));
if (process.env.GITHUB_STEP_SUMMARY) {
  appendFileSync(process.env.GITHUB_STEP_SUMMARY, md);
}
process.exit(0);
