// Tells from its first bytes whether a stream can be read front to back.

/** What may come before the boxes that matter. pnot is QuickTime's preview. */
const SKIPPED = new Set(["ftyp", "styp", "free", "skip", "wide", "uuid", "pdin", "pnot", "junk"]);

/**
 * The core can go back to what it still holds, at least this much: an index
 * after audio of up to this size is read anyway.
 */
const HELD = 512 * 1024;

/** How far to look before giving up and letting the core find out. */
export const SNIFF_BYTES = 64 * 1024;

/**
 * For an MP4 whose audio comes before its index: "seek" when that is too much
 * audio for a stream, "held" when the core can still go back over it, though
 * the MP4 demuxer may then miss some. "stream" for anything else, and "more"
 * while it cannot be told yet. `ended` says that `data` is the whole file.
 */
export const sniff = (data: Uint8Array, ended: boolean): "stream" | "held" | "seek" | "more" => {
  const view = new DataView(data.buffer, data.byteOffset, data.byteLength);
  const more = ended ? "stream" : "more";

  for (let pos = 0; ; ) {
    if (pos + 8 > data.length) return more;

    const type = String.fromCharCode(...data.subarray(pos + 4, pos + 8));
    let size = view.getUint32(pos);

    if (size === 1) {
      if (pos + 16 > data.length) return more;
      size = Number(view.getBigUint64(pos + 8));
    } else if (size === 0) {
      size = Infinity; // to the end of the file
    }

    if (size < 8) return "stream"; // not boxes

    if (type === "mdat") return pos + size <= HELD ? "held" : "seek";

    // moof: fragments, which come in order.
    if (!SKIPPED.has(type) || size === Infinity) return "stream";

    pos += size;
  }
};
