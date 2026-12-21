---
<p align="center">
  <a href="#">
    <img alt="ffmpeg.wasm" width="128px" height="128px" src="https://github.com/ffmpegwasm/ffmpeg.wasm/blob/main/apps/website/static/img/logo192.png"></img>
  </a>
</p>

# ffmpeg.wasm

ffmpeg.wasm is a pure Webassembly / Javascript port of FFmpeg. It enables video & audio record, convert and stream right inside browsers.

[![stability-experimental](https://img.shields.io/badge/stability-experimental-orange.svg)](https://github.com/emersion/stability-badges#experimental)
[![Node Version](https://img.shields.io/node/v/@ffmpeg/ffmpeg.svg)](https://img.shields.io/node/v/@ffmpeg/ffmpeg.svg)
[![Actions Status](https://github.com/ffmpegwasm/ffmpeg.wasm/workflows/CI/badge.svg)](https://github.com/ffmpegwasm/ffmpeg.wasm/actions)
![npm (tag)](https://img.shields.io/npm/v/@ffmpeg/ffmpeg/latest)
[![Maintenance](https://img.shields.io/badge/Maintained%3F-yes-green.svg)](https://github.com/ffmpegwasm/ffmpeg.wasm/graphs/commit-activity)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](https://opensource.org/licenses/MIT)
[![Downloads Total](https://img.shields.io/npm/dt/@ffmpeg/ffmpeg.svg)](https://www.npmjs.com/package/@ffmpeg/ffmpeg)
[![Downloads Month](https://img.shields.io/npm/dm/@ffmpeg/ffmpeg.svg)](https://www.npmjs.com/package/@ffmpeg/ffmpeg)
[![Netlify Status](https://api.netlify.com/api/v1/badges/1943b6d3-45ad-4b46-bfba-cb8d5716604c/deploy-status)](https://app.netlify.com/sites/ffmpegwasm/deploys)

Join us on Discord!

[![Discord](https://dcbadge.vercel.app/api/server/NjGMaqqfm5)](https://discord.gg/NjGMaqqfm5)

## Demo

Try the [in-browser converter demo](https://ffmpegwasm.lucasgelfond.online/) powered by `ffmpeg.wasm`:

[![ffmpeg.wasm demo](https://ffmpegwasm.lucasgelfond.online/og-preview.gif)](https://ffmpegwasm.lucasgelfond.online/)

## Documentation

- [Introduction](https://ffmpegwasm.netlify.app/docs/overview)
- [Getting
    Started](https://ffmpegwasm.netlify.app/docs/getting-started/installation)
- [API](https://ffmpegwasm.netlify.app/docs/api/ffmpeg/)
- [FAQ](https://ffmpegwasm.netlify.app/docs/faq)
- [Contribution](https://ffmpegwasm.netlify.app/docs/contribution/core)

## Releasing (Maintainers)

Publishing a GitHub Release (or manually running [`.github/workflows/release.yml`](.github/workflows/release.yml) with a tag) builds the WASM cores, uploads all 5 `.tgz` tarballs + `SHA256SUMS.txt` to the GitHub Release, and **stages** every package on npm via OIDC Trusted Publishing (`npm stage publish`).

**Packages do not go live on npm automatically.** Trusted publishing is configured as staged-only, so after the workflow finishes a maintainer must still complete publishing locally with 2FA for **all 5 packages** (`@ffmpeg/types`, `@ffmpeg/util`, `@ffmpeg/core`, `@ffmpeg/core-mt`, `@ffmpeg/ffmpeg`) so they stay in sync:

- Approve each staged package via `npm stage list` and `npm stage approve <stage-id>` (requires npm CLI `>= 11.15.0`, or approve under **Staged Packages** on npmjs.com), **or**
- Publish the packed `.tgz` tarballs directly with `npm publish <tarball> --access public` after `npm login` (in dependency order: `types` → `util` → `core` → `core-mt` → `ffmpeg`).

Please sponsor ffmpeg.wasm to make it sustainable. :heart:
