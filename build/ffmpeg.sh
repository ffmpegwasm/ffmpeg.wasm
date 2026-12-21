#!/bin/bash

set -euo pipefail

CONF_FLAGS=(
  --target-os=none              # disable target specific configs
  --arch=wasm32                 # enable ARCH_WASM=1 and libavcodec/wasm/
  --enable-cross-compile        # use cross compile configs
  # keep asm enabled so configure checks wasm_simd128.h -> HAVE_SIMD128=1
  --disable-stripping           # disable stripping as it won't work
  --disable-programs            # disable ffmpeg, ffprobe and ffplay build
  --disable-doc                 # disable doc build
  --disable-debug               # disable debug mode
  --disable-runtime-cpudetect   # disable cpu detection
  --disable-autodetect          # disable env auto detect
  --pkg-config-flags=--static   # static libraries also need their private dependencies
  --disable-network             # no sockets in a browser; untrusted args could otherwise open WebSockets

  # assign toolchains and extra flags
  --nm=emnm
  --ar=emar
  --ranlib=emranlib
  --cc=emcc
  --cxx=em++
  --objcc=emcc
  --dep-cc=emcc
  --extra-cflags="$CFLAGS"
  --extra-cxxflags="$CXXFLAGS"
  --extra-ldflags="-sDEFAULT_TO_CXX"   # x265, zimg and harfbuzz are C++
)

emconfigure ./configure "${CONF_FLAGS[@]}" $@
emmake make -j"$(nproc)"
