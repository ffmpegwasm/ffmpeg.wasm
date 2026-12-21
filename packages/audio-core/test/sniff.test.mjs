// What sniff() tells from the first bytes of a stream: `npm test`, after
// `npm run build`.
import assert from "node:assert/strict";
import { test } from "node:test";
import { sniff } from "../dist/sniff.js";

/** A box header, followed by as much of its body as is given. */
const box = (type, size, body = 0) => {
  const large = size > 0xffffffff;
  const bytes = new Uint8Array((large ? 16 : 8) + body);
  const view = new DataView(bytes.buffer);
  view.setUint32(0, large ? 1 : size);
  [...type].forEach((c, i) => (bytes[4 + i] = c.charCodeAt(0)));
  if (large) view.setBigUint64(8, BigInt(size));
  return bytes;
};
const file = (...parts) => {
  const all = new Uint8Array(parts.reduce((size, part) => size + part.length, 0));
  parts.reduce((pos, part) => (all.set(part, pos), pos + part.length), 0);
  return all;
};
const ftyp = box("ftyp", 24, 16);

test("an index first, or fragments, can be streamed", () => {
  assert.equal(sniff(file(ftyp, box("moov", 5000)), false), "stream");
  assert.equal(sniff(file(ftyp, box("free", 100, 92), box("moov", 5000)), false), "stream");
  assert.equal(sniff(file(box("ftyp", 24, 16), box("moof", 900)), false), "stream");
});

test("audio before the index has to be seeked, unless the core holds all of it", () => {
  assert.equal(sniff(file(ftyp, box("mdat", 4e6)), false), "seek");
  assert.equal(sniff(file(ftyp, box("free", 8), box("mdat", 4e6)), false), "seek");
  assert.equal(sniff(file(ftyp, box("mdat", 6e9)), false), "seek"); // a 64-bit size
  assert.equal(sniff(file(ftyp, box("mdat", 0)), false), "seek"); // to the end of the file
  assert.equal(sniff(box("mdat", 4e6), false), "seek"); // old QuickTime, without ftyp
  assert.equal(sniff(file(ftyp, box("mdat", 100000)), false), "stream");
});

test("it waits for the header of the next box", () => {
  assert.equal(sniff(ftyp.subarray(0, 5), false), "more");
  assert.equal(sniff(file(ftyp, box("free", 100, 10)), false), "more");
  assert.equal(sniff(file(ftyp, box("mdat", 6e9).subarray(0, 12)), false), "more");
  assert.equal(sniff(file(ftyp, box("free", 100, 10)), true), "stream");
});

test("anything else is left to the core", () => {
  assert.equal(sniff(new TextEncoder().encode("RIFF\x24\x00\x00\x00WAVEfmt "), false), "stream");
  assert.equal(sniff(new TextEncoder().encode("ID3\x04\x00\x00\x00\x00\x00\x00"), false), "stream");
  assert.equal(sniff(new Uint8Array(3), true), "stream");
  assert.equal(sniff(new Uint8Array(16), false), "stream"); // a box of size 0 that is not mdat
  assert.equal(sniff(file(ftyp, box("free", 0)), false), "stream");
});
