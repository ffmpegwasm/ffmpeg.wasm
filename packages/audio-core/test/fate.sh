#!/bin/bash
# Downloads the audio of FFmpeg's FATE suite (https://fate-suite.ffmpeg.org/),
# about 550 MB in 735 files, for fate.py and fate.html, and lists them in
# list.json.
#
#   test/fate.sh [<dir>]        by default test/fate, which git ignores
#
# Run it again to bring the files up to date.

set -uo pipefail

DIR=${1:-$(dirname "$0")/fate}

# The folders with audio in a format of build/ffmpeg-audio.sh, or close to one.
FOLDERS="
  aac ac3 aea amrnb amrwb asf atrac1 atrac3 atrac3p audiomatch caf dss dts eac3
  flv gapless gsm id3v2 isom lossless-audio mkv mov mp3-conformance mpegaudio
  musepack ogg ogg-flac ogg-opus ogg-vorbis oma opus pcm-dvd probe-format qcp
  qt-surge-suite real realaudio sol truehd vorbis w64 wav wavpack wmapro wmav2
  wmavoice xwma
"

mkdir -p "$DIR"
for folder in $FOLDERS; do
  # macOS's rsync cannot give the folders the server's group bits, says so and
  # exits with 1. The files come all the same.
  rsync -rt "rsync://fate-suite.ffmpeg.org/fate-suite/$folder" "$DIR/" 2>&1 |
    grep -v "Operation not permitted" || true
done

# Every file, but checksums, references and pictures.
(cd "$DIR" && find . -type f | sed 's|^\./||' |
  grep -viE '\.(md5|txt|sha1|crc|ref|pgm|ppm|png|jpg|log|cue|nfo|sh|json)$' | sort |
  node -e 'process.stdout.write(JSON.stringify(require("fs").readFileSync(0, "utf8").trim().split("\n")))' \
  > list.json)
echo "$(node -e 'console.log(require(process.argv[1]).length)' "$(cd "$DIR" && pwd)/list.json") files in $DIR"
