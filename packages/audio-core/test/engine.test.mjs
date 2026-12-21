// The engine and the wasm under Node: `npm test`, after `make audio-core` and
// `npm run build`.
import assert from "node:assert/strict";
import { openAsBlob } from "node:fs";
import { after, before, test } from "node:test";
import { fileURLToPath } from "node:url";
import { createEngine } from "../dist/engine.js";
import { npyHeader } from "../dist/npy.js";
import { boxes, makeWav } from "./audio.mjs";

const path = (name) => fileURLToPath(new URL(`../dist/${name}`, import.meta.url));
const listeners = new Map();
let engine;
let nextId = 1;
// Emscripten's threads do not keep Node alive.
const alive = setInterval(() => {}, 1000);

before(async () => {
  engine = await createEngine(
    { coreURL: path("audio-core.js"), wasmURL: path("audio-core.wasm"), encoders: 4 },
    (message) => listeners.get(message.id)?.(message)
  );
});
after(() => {
  clearInterval(alive);
  // The threads are parked, but still there.
  setImmediate(() => process.exit());
});

/**
 * Runs one job. `input` is a Blob, or an array of chunks for a stream. Resolves
 * with the last message, and everything that came before it.
 */
const run = (input, options, { cancelAfter, unread, onMessage } = {}) =>
  new Promise((resolve) => {
    const id = nextId++;
    const chunks = input instanceof Blob ? undefined : [...input];
    const output = [];
    const features = [];
    const percents = [];
    let info;
    listeners.set(id, (message) => {
      onMessage?.(message);
      switch (message.type) {
        case "opened":
          info = message.info;
          engine({ type: "run", id, options });
          break;
        case "pull": {
          const chunk = chunks.shift() ?? null;
          setImmediate(() => engine(chunk instanceof Error ? { type: "chunk-failed", id } : { type: "chunk", id, chunk }));
          break;
        }
        case "output":
          (message.stream === "audio" ? output : features).push(message.data);
          if (!unread) engine({ type: "taken", id, stream: message.stream, size: message.data.length });
          break;
        case "progress":
          percents.push(message.percent);
          break;
        default:
          listeners.delete(id);
          resolve({ ...message, info, percents, output: new Uint8Array(Buffer.concat(output)), features: Buffer.concat(features) });
      }
    });
    engine({ type: "open", id, file: chunks ? undefined : input });
    if (cancelAfter !== undefined) setTimeout(() => engine({ type: "cancel", id }), cancelAfter);
  });

const split = (data, size) => Array.from({ length: Math.ceil(data.length / size) }, (_, i) => data.slice(i * size, (i + 1) * size));
const mp4 = { output: "mp4", sampleRate: 44100 };

test("a WAV becomes fragmented MP4, with waveform and loudness", async () => {
  const done = await run(new Blob([makeWav(25)]), { ...mp4, waveform: 1800, measure: true });
  assert.equal(done.type, "finished");
  assert.deepEqual(done.info, {
    format: "wav", codec: "pcm_s16le", sampleRate: 44100, channels: 2, duration: 25, durationIsExact: true,
  });
  assert.equal(done.result.duration, 25);
  assert.equal(done.result.waveform.length, 1800);
  assert.equal(Math.max(...done.result.waveform), 1);
  assert.ok(done.result.loudness > -20 && done.result.loudness < -5, `loudness ${done.result.loudness}`);
  assert.ok(done.result.truePeak > -6 && done.result.truePeak < 1, `peak ${done.result.truePeak}`);
  // 25 s in fragments of 10 s.
  assert.deepEqual(boxes(done.output), ["ftyp", "moov", "moof", "mdat", "moof", "mdat", "moof", "mdat", "mfra"]);
});

test("with a part size, the MP4 has gaps, and no fragment crosses a part", async () => {
  const wav = new Blob([makeWav(45)]);
  const partSize = 500000;
  const plain = await run(wav, mp4);
  const { output } = await run(wav, { ...mp4, partSize });
  const fragments = Array(5).fill(["moof", "mdat"]).flat();
  assert.deepEqual(boxes(output), ["ftyp", "moov", "free", ...fragments]);

  const view = new DataView(output.buffer);
  const size = (at) => view.getUint32(at);
  let at = size(0) + size(size(0)) + 97;
  while (at < output.length) {
    const end = at + size(at) + size(at + size(at));
    assert.equal(Math.floor(at / partSize), Math.floor((end - 1) / partSize));
    at = end;
  }
  const decode = async (data) => (await run(new Blob([data]), { output: "s16" })).output;
  assert.deepEqual(await decode(output), await decode(plain.output));
  assert.equal((await run(wav, { ...mp4, partSize: 100000 })).code, "failed");
});

test("its output can be read back, also as a stream of odd chunks", async () => {
  const { output } = await run(new Blob([makeWav(12)]), mp4);
  const file = await run(new Blob([output]), { output: "s16" });
  const stream = await run(split(output, 7777), { output: "s16" });
  assert.equal(file.info.codec, "aac");
  assert.ok(Math.abs(file.result.duration - 12) < 0.1);
  assert.deepEqual(stream.output, file.output);
});

test("AAC that FFmpeg's own decoder cannot manage goes to fdk-aac, at the level it was recorded at", async () => {
  const rms = (pcm) => {
    const samples = new Float32Array(pcm.buffer, pcm.byteOffset, pcm.length / 4);
    return 10 * Math.log10(samples.reduce((sum, x) => sum + x * x, 0) / samples.length);
  };
  const decode = async (name) => run(await openAsBlob(new URL(`fixtures/${name}`, import.meta.url)), { output: "f32" });
  // [file, seconds, level]. The last two ask players to turn them down, by 5 and 21 dB.
  const files = [["eld-sbr.m4a", 2, -13.2], ["xhe-config-change.m4a", 4.087, -25.3], ["xhe-sine.m4a", 6, -7.1]];
  for (const [name, seconds, level] of files) {
    const { type, info, result, output } = await decode(name);
    assert.equal(type, "finished", name);
    assert.equal(info.codec, "libfdk_aac", name);
    assert.ok(Math.abs(result.duration - seconds) < 0.05, `${name}: ${result.duration} s`);
    assert.ok(Math.abs(rms(output) - level) < 1, `${name}: ${rms(output)} dB`);
  }
});

test("features come as rows, in the shape the result says", async () => {
  const wav = new Blob([makeWav(25)]);
  const { result, features, output } = await run(wav, { ...mp4, features: true, waveform: 100, measure: true });
  assert.deepEqual(result.features, { version: 1, rows: 1 + Math.floor((25 * 22050) / 512), columns: 171 });
  assert.equal(features.length, result.features.rows * 171 * 2);
  // The bursts come twice a second.
  assert.ok(Math.abs(result.tempo - 120) < 5, `tempo ${result.tempo}`);
  assert.deepEqual(output, (await run(wav, mp4)).output);

  const header = npyHeader(result.features);
  assert.equal(header.length % 64, 0);
  assert.equal(new DataView(header.buffer).getUint16(8, true), header.length - 10);
  assert.match(String.fromCharCode(...header), /^\x93NUMPY\x01\x00..\{'descr': '<f2', 'fortran_order': False, 'shape': \(1077, 171\), \} *\n$/s);
});

test("progress never goes back, and stays below 100 until the end", async () => {
  const { percents } = await run(new Blob([makeWav(600)]), mp4);
  assert.ok(percents.length > 5, percents.join(" "));
  assert.deepEqual(percents, [...percents].sort((a, b) => a - b));
  assert.ok(percents.at(-1) <= 99);
});

test("errors have a code", async () => {
  const wav = makeWav(5);
  const code = async (...args) => (await run(...args)).code;
  assert.equal(await code(new Blob(["this is not audio"]), mp4), "unsupported");
  assert.equal(await code(new Blob([]), mp4), "unsupported");
  assert.equal(await code(new Blob([wav]), { ...mp4, maxSeconds: 4 }), "too-long");
  assert.equal(await code([...split(wav, 1e5).slice(0, 5), new Error()], mp4), "read-failed");
  const unreadable = new Blob([wav]);
  unreadable.slice = () => ({ arrayBuffer: () => Promise.reject(new Error("gone")) });
  assert.equal(await code(unreadable, mp4), "read-failed");

  // The sound before its format: the demuxer has to look ahead.
  const dataFirst = new Uint8Array(wav.length);
  dataFirst.set(wav.subarray(0, 12));
  dataFirst.set(wav.subarray(36), 12);
  dataFirst.set(wav.subarray(12, 36), wav.length - 24);
  assert.equal(await code(split(dataFirst, 1e5), mp4), "needs-seek");
  assert.equal((await run(new Blob([dataFirst]), mp4)).type, "finished");
  // A codec this build does not have: seeking would not help.
  const unknownCodec = wav.slice();
  new DataView(unknownCodec.buffer).setUint16(20, 0x1234, true);
  assert.equal(await code(split(unknownCodec, 1e5), mp4), "unsupported");
});

test("several jobs at once", async () => {
  const wavs = [makeWav(30), makeWav(20), makeWav(10)];
  const alone = [];
  for (const wav of wavs) alone.push(await run(new Blob([wav]), mp4));
  const together = await Promise.all(wavs.map((wav) => run(new Blob([wav]), mp4)));
  together.forEach((job, i) => assert.deepEqual(job.output, alone[i].output));
});

test("cancelling at any moment, 300 times, with and without reading", async () => {
  const wav = new Blob([makeWav(60)]);
  const chunks = split(new Uint8Array(await wav.arrayBuffer()), 100000);
  const before = (await run(wav, { ...mp4, waveform: 100 })).output;
  const ends = {};
  for (let i = 0; i < 300; i++) {
    const input = i % 3 ? wav : chunks;
    const { type, code } = await run(input, { ...mp4, waveform: 100, measure: true, features: i % 5 > 2 }, { cancelAfter: (i * 7) % 200, unread: i % 2 > 0 });
    ends[code ?? type] = (ends[code ?? type] ?? 0) + 1;
  }
  assert.ok(ends.cancelled > 200, JSON.stringify(ends));
  assert.equal(Object.keys(ends).filter((end) => end !== "cancelled" && end !== "finished").length, 0, JSON.stringify(ends));
  assert.deepEqual((await run(wav, { ...mp4, waveform: 100 })).output, before);
});
