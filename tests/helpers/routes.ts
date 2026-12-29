import { readFile } from "node:fs/promises";
import type { IncomingMessage, ServerResponse } from "node:http";
import { join } from "node:path";
import { gzipSync } from "node:zlib";

interface ViteDevServerLike {
  config: { root: string };
  middlewares: {
    use: (path: string, handler: (req: IncomingMessage, res: ServerResponse) => void | Promise<void>) => void;
  };
}

// /__test/gzip/<path>, /__test/nolength/<path> and /__test/echo?body=<text>
export const testRoutes = () => ({
  name: "test-routes",
  configureServer(server: ViteDevServerLike) {
    server.middlewares.use("/__test", async (req, res) => {
      const url = new URL(req.url ?? "/", "http://localhost");
      const [, route, ...path] = url.pathname.split("/");
      if (route === "echo") return void res.end(url.searchParams.get("body"));
      if (route === "status") {
        res.writeHead(Number(path[0]) || 404, { "Content-Type": "text/plain" });
        return void res.end("error");
      }

      const body = await readFile(join(server.config.root, ...path));
      if (route === "gzip") {
        const gzipped = gzipSync(body);
        res.writeHead(200, { "Content-Encoding": "gzip", "Content-Length": gzipped.length });
        return void res.end(gzipped);
      }
      res.write(body.subarray(0, body.length / 2));
      res.end(body.subarray(body.length / 2));
    });
  },
});
