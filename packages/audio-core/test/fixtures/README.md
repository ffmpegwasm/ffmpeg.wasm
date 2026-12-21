Kinds of AAC that cannot be made on every machine, for `engine.test.mjs`.

- `eld-sbr.m4a`: two seconds of `makeWav` from `audio.mjs` as AAC-ELD with SBR, by
  `afconvert -f m4af -d aacf -b 64000` on macOS.
- `xhe-config-change.m4a`, `xhe-sine.m4a`: xHE-AAC from Android's test suite (Apache License 2.0),
  `noise_2ch_44_1khz_aot42_19_lufs_config_change_mp4.m4a` and `sine_2ch_48khz_aot42_seek_mp4.m4a` in
  https://android.googlesource.com/platform/cts/+/refs/heads/main/tests/tests/media/decoder/res/raw/

And for `browser.html`:

- `moov-last.m4a`: 40 seconds of a tone as AAC, with its index after 636 kB of
  audio, too far for a stream: `ffmpeg -f lavfi -i "sine=frequency=330:duration=40,tremolo=f=2" -ac 2
  -c:a aac -b:a 128k -map_metadata -1 -fflags +bitexact -flags:a +bitexact moov-last.m4a`.
