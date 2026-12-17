#!/bin/bash
# Builds the FFmpeg libraries that packages/audio-core links against: demuxers
# and decoders for a wide range of audio formats, AAC encoding, the mp4 muxer
# and the few audio filters the engine uses. No programs.
#
#   ffmpeg-audio.sh <source dir> <build dir> <wasm|native> [extra configure flags]
#
# Both targets share one component list, so the native tests run the code that
# ships in the wasm. CFLAGS and LDFLAGS are taken from the environment, and
# fdk-aac is found through PKG_CONFIG_PATH.
#
# --enable-gpl and --enable-nonfree are left out on purpose: nothing below
# needs them, and together they would make the served wasm unredistributable.

set -euo pipefail

SRC=$(cd "$1" && pwd)
BUILD=$2
TARGET=$3
shift 3

DEMUXERS="
  aac ac3 aea aiff amr ape asf au avi caf dsf dts eac3 flac flv loas m4v matroska
  mov mp3 mpc mpc8 ogg oma rm shorten tak truehd tta w64 wav wv xwma
  pcm_alaw pcm_mulaw pcm_f32be pcm_f32le pcm_f64be pcm_f64le pcm_s8 pcm_u8
  pcm_s16be pcm_s16le pcm_s24be pcm_s24le pcm_s32be pcm_s32le
  pcm_u16be pcm_u16le pcm_u24be pcm_u24le pcm_u32be pcm_u32le
"
DECODERS="
  aac aac_latm libfdk_aac ac3 eac3 alac als amrnb amrwb ape
  atrac1 atrac3 atrac3p cook dca flac gsm gsm_ms mlp truehd
  mp1 mp1float mp2 mp2float mp3 mp3float mp3adu mp3adufloat mp3on4 mp3on4float
  mpc7 mpc8 opus ra_144 ra_288 ralf shorten speex tak tta vorbis wavpack
  wmalossless wmapro wmav1 wmav2 wmavoice
  adpcm_ima_qt adpcm_ima_wav adpcm_ms
  dsd_lsbf dsd_lsbf_planar dsd_msbf dsd_msbf_planar
  pcm_alaw pcm_mulaw pcm_bluray pcm_dvd pcm_lxf
  pcm_f32be pcm_f32le pcm_f64be pcm_f64le pcm_s8 pcm_s8_planar pcm_u8
  pcm_s16be pcm_s16be_planar pcm_s16le pcm_s16le_planar
  pcm_s24be pcm_s24daud pcm_s24le pcm_s24le_planar
  pcm_s32be pcm_s32le pcm_s32le_planar
  pcm_u16be pcm_u16le pcm_u24be pcm_u24le pcm_u32be pcm_u32le
"
PARSERS="aac aac_latm ac3 amr cook dca flac gsm mlp mpegaudio opus tak vorbis"
ENCODERS="libfdk_aac"
MUXERS="mp4"
FILTERS="adumpwave aformat anull aresample ebur128 loudnorm"

COMPONENTS=()
enable() { local kind=$1 name; shift; for name in "$@"; do COMPONENTS+=("--enable-$kind=$name"); done; }
# Unquoted on purpose: the lists are split into words.
enable demuxer $DEMUXERS
enable decoder $DECODERS
enable parser $PARSERS
enable encoder $ENCODERS
enable muxer $MUXERS
enable filter $FILTERS

CONF_FLAGS=(
  --disable-everything
  --disable-autodetect
  --disable-programs
  --disable-doc
  --disable-debug
  --disable-avdevice
  --disable-swscale
  --disable-network
  --enable-pthreads
  --enable-static
  --disable-shared
  --enable-libfdk-aac
  --pkg-config-flags=--static
  "${COMPONENTS[@]}"
)

if [ "$TARGET" = wasm ]; then
  CONF_FLAGS+=(
    --target-os=none
    --arch=x86_32
    --enable-cross-compile
    --disable-asm
    --disable-stripping
    --disable-runtime-cpudetect
    --nm=emnm --ar=emar --ranlib=emranlib
    --cc=emcc --cxx=em++ --objcc=emcc --dep-cc=emcc
  )
  CONFIGURE="emconfigure $SRC/configure"
  MAKE="emmake make"
else
  CONFIGURE=$SRC/configure
  MAKE=make
fi

mkdir -p "$BUILD"
cd "$BUILD"
$CONFIGURE "${CONF_FLAGS[@]}" --extra-cflags="${CFLAGS:-}" --extra-cxxflags="${CFLAGS:-}" --extra-ldflags="${LDFLAGS:-}" "$@" | tee configure.log
# configure only warns about a component name it does not know.
if grep -q 'did not match anything' configure.log; then
  echo "ffmpeg-audio.sh: unknown component, see above" >&2
  exit 1
fi
$MAKE -j"$(nproc)"
