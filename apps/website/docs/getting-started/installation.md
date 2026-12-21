import Tabs from '@theme/Tabs';
import TabItem from '@theme/TabItem';

# Installation

:::note
ffmpeg.wasm runs in browsers and in Node.js 22+; see [FAQ](/docs/faq) for
details.
:::

## Package Managers

Install ffmpeg.wasm using npm, pnpm, or yarn:

<Tabs>
<TabItem value="npm" label="npm" default>

```bash
npm install @ffmpeg/ffmpeg @ffmpeg/util
```

</TabItem>
<TabItem value="pnpm" label="pnpm">

```bash
pnpm add @ffmpeg/ffmpeg @ffmpeg/util
```

</TabItem>
<TabItem value="yarn" label="yarn">

```bash
yarn add @ffmpeg/ffmpeg @ffmpeg/util
```

</TabItem>
</Tabs>

If you are running in Node.js or self-hosting the WebAssembly cores on your own
server, also install the matching core package(s):

<Tabs>
<TabItem value="npm" label="npm" default>

```bash
npm install @ffmpeg/core @ffmpeg/core-mt
```

</TabItem>
<TabItem value="pnpm" label="pnpm">

```bash
pnpm add @ffmpeg/core @ffmpeg/core-mt
```

</TabItem>
<TabItem value="yarn" label="yarn">

```bash
yarn add @ffmpeg/core @ffmpeg/core-mt
```

</TabItem>
</Tabs>

:::info
As `@ffmpeg/ffmpeg` spawns a web worker, you cannot import `@ffmpeg/ffmpeg` from a CDN like
jsDelivr directly. It is recommended to install it via npm (or download the release tarballs)
and serve it from your own origin.
:::

## Self-Hosting Assets

To host all JavaScript, Worker, and WebAssembly files on your own server with matching
versions, install the same version of `@ffmpeg/ffmpeg`, `@ffmpeg/core`, and (if needed)
`@ffmpeg/core-mt` from npm (or download the matching `.tgz` tarballs attached to each
[GitHub Release](https://github.com/ffmpegwasm/ffmpeg.wasm/releases)) and copy their `dist/`
files to your static assets directory:

| Package | Build | Files to serve |
| --- | --- | --- |
| `@ffmpeg/ffmpeg` | ESM (bundlers / module workers) | `dist/esm/worker.js` (and `index.js`, `classes.js`, `const.js`, `errors.js`, `utils.js`, `types.js`) |
| `@ffmpeg/ffmpeg` | UMD (classic script) | `dist/umd/ffmpeg.js` and `dist/umd/43.ffmpeg.js` |
| `@ffmpeg/core` | Single-threaded (default Asyncify) | `dist/esm/ffmpeg-core.js` + `dist/esm/ffmpeg-core.wasm` (or `dist/umd/` for classic workers) |
| `@ffmpeg/core` | Single-threaded JSPI (opt-in) | `dist/esm/ffmpeg-core-jspi.js` + `dist/esm/ffmpeg-core-jspi.wasm` (or `dist/umd/`) |
| `@ffmpeg/core-mt` | Multi-threaded | `dist/esm/ffmpeg-core.js` + `dist/esm/ffmpeg-core.wasm` (or `dist/umd/`) |

Then pass your self-hosted URLs to `ffmpeg.load()` (same-origin URLs do not need `toBlobURL()`):

```js
await ffmpeg.load({
  // Optional: only needed if your bundler does not automatically bundle worker.js
  // classWorkerURL: "/assets/ffmpeg/worker.js",
  coreURL: "/assets/core/ffmpeg-core.js",
  wasmURL: "/assets/core/ffmpeg-core.wasm",
});
```

:::note
- In `0.13.0+`, there is **no `ffmpeg-core.worker.js`** file for `@ffmpeg/core-mt`, and the
  `workerURL` option of `load()` is deprecated and ignored.
- `@ffmpeg/core-mt` requires your page to be cross-origin isolated (`Cross-Origin-Opener-Policy: same-origin`
  and `Cross-Origin-Embedder-Policy: require-corp` or `credentialless`).
- Use `dist/esm/` files when `@ffmpeg/ffmpeg` runs as a module worker (Vite, Webpack, Turbopack,
  native ESM), and `dist/umd/` files when using the UMD bundle (`dist/umd/ffmpeg.js`).
:::
