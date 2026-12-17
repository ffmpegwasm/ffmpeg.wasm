// Test signals, for Node and the browser.

/** A stereo WAV: a tone in each ear, and a burst of noise twice a second. */
export const makeWav = (seconds, rate = 44100) => {
  const samples = Math.round(seconds * rate);
  const buffer = new ArrayBuffer(44 + samples * 4);
  const view = new DataView(buffer);
  const text = (pos, value) => [...value].forEach((c, i) => view.setUint8(pos + i, c.charCodeAt(0)));
  text(0, "RIFF");
  view.setUint32(4, 36 + samples * 4, true);
  text(8, "WAVEfmt ");
  view.setUint32(16, 16, true);
  view.setUint16(20, 1, true);
  view.setUint16(22, 2, true);
  view.setUint32(24, rate, true);
  view.setUint32(28, rate * 4, true);
  view.setUint16(32, 4, true);
  view.setUint16(34, 16, true);
  text(36, "data");
  view.setUint32(40, samples * 4, true);
  let seed = 1;
  for (let i = 0; i < samples; i++) {
    seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0;
    const t = i / rate;
    const burst = 0.4 * Math.exp(-((t * 2) % 1) * 8) * (seed / 2 ** 31 - 1);
    view.setInt16(44 + i * 4, (0.3 * Math.sin(2 * Math.PI * 330 * t) + burst) * 32767, true);
    view.setInt16(46 + i * 4, (0.3 * Math.sin(2 * Math.PI * 440 * t) + burst) * 32767, true);
  }
  return new Uint8Array(buffer);
};

/** The size and type of each top-level box of an MP4. */
export const boxes = (data) => {
  const view = new DataView(data.buffer, data.byteOffset, data.byteLength);
  const found = [];
  for (let pos = 0; pos < data.length; pos += view.getUint32(pos)) {
    found.push(String.fromCharCode(...data.subarray(pos + 4, pos + 8)));
  }
  return found;
};
