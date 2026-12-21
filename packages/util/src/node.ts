// Node.js entry of @ffmpeg/util (the "node" export condition). fetchFile also
// reads local files when passed an explicit file: URL object (e.g.
// pathToFileURL(path)), and Blobs without FileReader, which Node.js lacks.
// Plain strings are never treated as local paths so callers passing a
// user-supplied URL cannot be tricked into reading arbitrary files on disk.
import { readFile } from "node:fs/promises";
import { fileURLToPath } from "node:url";
import { fetchFile as fetchFileBrowser } from "./index.js";

export * from "./index.js";

export const fetchFile = async (
  file?: string | URL | File | Blob
): Promise<Uint8Array> => {
  if (file instanceof URL && file.protocol === "file:") {
    return new Uint8Array(await readFile(fileURLToPath(file.href)));
  }
  if (file instanceof Blob) {
    return new Uint8Array(await file.arrayBuffer());
  }
  return fetchFileBrowser(file as string | File | Blob);
};
