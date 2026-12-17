// Serves this package with the headers SharedArrayBuffer needs:
//   node test/serve.mjs [port], then open /test/browser.html
import { createReadStream, statSync } from "node:fs";
import { createServer } from "node:http";
import { extname, join, normalize } from "node:path";
import { fileURLToPath } from "node:url";

const root = fileURLToPath(new URL("..", import.meta.url));
const types = { ".html": "text/html", ".js": "text/javascript", ".mjs": "text/javascript", ".wasm": "application/wasm" };

createServer((request, response) => {
  const path = join(root, normalize(new URL(request.url, "http://x").pathname));
  const found = path.startsWith(root) && statSync(path, { throwIfNoEntry: false })?.isFile();
  response.writeHead(found ? 200 : 404, {
    "content-type": types[extname(path)] ?? "application/octet-stream",
    "cross-origin-opener-policy": "same-origin",
    "cross-origin-embedder-policy": "require-corp",
    "cache-control": "no-store",
  });
  if (found) createReadStream(path).pipe(response);
  else response.end();
}).listen(+(process.argv[2] ?? 3002), "127.0.0.1");
