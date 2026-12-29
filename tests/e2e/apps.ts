// End-to-end tests of the example apps in apps/: starts each one's dev server,
// loads ffmpeg-core (this repository's build, in place of jsDelivr's) and
// transcodes its sample video in Chromium.
//
//   pnpm test:e2e:apps                  every app
//   pnpm test:e2e:apps react-vite-app   some of them
import { spawn } from "node:child_process";
import { join } from "node:path";
import { setTimeout as sleep } from "node:timers/promises";
import { chromium } from "playwright";
import { root } from "../helpers/server.ts";
import { hermeticContext, runner } from "./lib.ts";

// The dev server command of each app, with the port to use.
const APPS: Record<string, (port: string) => string[]> = {
  "angular-app": (port) => ["ng", "serve", "--port", port],
  "nextjs-app": (port) => ["next", "dev", "--port", port],
  "react-vite-app": (port) => ["vite", "--port", port, "--strictPort"],
  "solidstart-app": (port) => ["vite", "dev", "--port", port, "--strictPort"],
  "sveltekit-app": (port) => ["vite", "dev", "--port", port, "--strictPort"],
  "vue-vite-app": (port) => ["vite", "--port", port, "--strictPort"],
};

async function waitUntilUp(url: string, deadline: number): Promise<boolean> {
  const up = await fetch(url).then((res) => res.ok, () => false);
  if (up || Date.now() > deadline) return up;
  await sleep(500);
  return waitUntilUp(url, deadline);
}

async function startApp(name: string, port: number) {
  const [bin, ...args] = APPS[name](String(port));
  const cwd = join(root, "apps", name);
  const server = spawn(join(cwd, "node_modules/.bin", bin), args, { cwd, stdio: "ignore", detached: true });
  const stop = () => {
    try {
      if (server.pid !== undefined) process.kill(-server.pid);
    } catch {}
  };
  const url = `http://localhost:${port}`;
  const up = await waitUntilUp(url, Date.now() + 120000);
  if (up) return { url, stop };
  stop();
  throw new Error(`${name} didn't start on ${url}`);
}

const names = process.argv.slice(2).length ? process.argv.slice(2) : Object.keys(APPS);
const browser = await chromium.launch();
const context = await hermeticContext(browser);
const { test, failures } = runner(context);

// Run apps with bounded concurrency so CI doesn't wait serially on 6 dev servers.
const CONCURRENCY = 3;
let next = 0;
await Promise.all(
  Array.from({ length: Math.min(CONCURRENCY, names.length) }, async () => {
    while (next < names.length) {
      const i = next++;
      const name = names[i];
      await test(`${name}: loads ffmpeg-core and transcodes its sample`, async (page) => {
        const app = await startApp(name, 5200 + i);
        try {
          await page.goto(app.url, { waitUntil: "networkidle" }); // hydrated, so clicks work
          const load = page.getByRole("button", { name: /^Load ffmpeg-core/ });
          if (await load.waitFor({ state: "visible", timeout: 30000 }).then(() => true, () => false)) {
            await load.click();
            await load.waitFor({ state: "detached", timeout: 60000 });
          }
          await page.getByRole("button", { name: /^(Transcode|Start)/ }).click({ timeout: 60000 });
          const video = await page.locator("video").elementHandle();
          await page.waitForFunction(
            (el) => {
              const v = el as HTMLVideoElement | null;
              return Boolean(v && v.src.startsWith("blob:") && v.readyState >= 1 && v.duration > 0);
            },
            video,
            { timeout: 300000 }
          );
        } finally {
          app.stop();
        }
      });
    }
  })
);

await browser.close();
process.exit(failures() ? 1 : 0);
