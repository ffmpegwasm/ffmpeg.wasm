import type { FeaturesInfo } from "./types.js";

/**
 * What goes before the rows to make them a NumPy file, which np.load() reads:
 * `new Blob([npyHeader(result.features), rows])`. The number of rows is only
 * known at the end, so it is not part of the stream.
 */
export const npyHeader = ({ rows, columns }: FeaturesInfo): Uint8Array<ArrayBuffer> => {
  const description = `{'descr': '<f2', 'fortran_order': False, 'shape': (${rows}, ${columns}), }`;
  // Magic, version and length take 10 bytes. The whole is a multiple of 64.
  const size = Math.ceil((10 + description.length + 1) / 64) * 64;
  const text = `\x93NUMPY\x01\x00\x00\x00${description.padEnd(size - 11)}\n`;
  const header = Uint8Array.from(text, (c) => c.charCodeAt(0));
  new DataView(header.buffer).setUint16(8, size - 10, true);
  return header;
};
