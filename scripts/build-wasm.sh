#!/usr/bin/env bash
# Builds @ffmpeg/core and @ffmpeg/core-mt with Docker, then the JS packages.
set -euo pipefail
cd "$(dirname "$0")/.."

if ! docker info >/dev/null 2>&1 && [ "$(uname -s)" = Darwin ]; then
  open -a Docker
  for _ in $(seq 60); do docker info >/dev/null 2>&1 && break; sleep 2; done
  docker info >/dev/null 2>&1 || { echo "Docker did not start within 120s" >&2; exit 1; }
fi

target="${1:-prd}"
case "$target" in
  prd|dev) ;;
  *) echo "Usage: $0 [prd|dev]" >&2; exit 1 ;;
esac

make "$target"
make "${target}-jspi"
make "${target}-mt"
pnpm build
