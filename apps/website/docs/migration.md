import MuiThemeProvider from "@site/src/components/common/MuiThemeProvider";
import Table from '@mui/material/Table';
import TableBody from '@mui/material/TableBody';
import TableCell from '@mui/material/TableCell';
import TableContainer from '@mui/material/TableContainer';
import TableHead from '@mui/material/TableHead';
import TableRow from '@mui/material/TableRow';
import Paper from '@mui/material/Paper';

# Migrating from 0.12.x to 0.13

- Both cores are FFmpeg 9 (`n9.0.2`, up from FFmpeg 5.1 in 0.12) built with
  Emscripten 6 (`6.0.10`).
- **Default core and opt-in builds:** `@ffmpeg/core` (single-threaded Asyncify)
  remains the default when `coreURL` is omitted and needs no special headers.
  The JSPI build (`@ffmpeg/core/jspi` / `CORE_JSPI_URL`) and multi-threaded
  `@ffmpeg/core-mt` (`CORE_MT_URL`) are opt-in. `@ffmpeg/core-mt` needs a
  cross-origin isolated page (`Cross-Origin-Opener-Policy: same-origin` and
  `Cross-Origin-Embedder-Policy: require-corp` or `credentialless`); without
  it `ffmpeg.load()` rejects with an explanation.
- **Codecs:** `libx265` is no longer included in `@ffmpeg/core` (it is only
  available in `@ffmpeg/core-mt`). `libdav1d` is added for AV1 decoding.
- **Network protocols disabled:** FFmpeg is built with `--disable-network`
  (no HTTP, RTSP, or RTMP inside WebAssembly). Fetch inputs in JavaScript and
  write or mount them into the virtual filesystem.
- **No `ffmpeg-core.worker.js`:** There is no `ffmpeg-core.worker.js` any more,
  and the `workerURL` option of `load()` is ignored.
- **Calling `load()` twice:** A second `load()` call now returns `false` and
  ignores new options instead of leaking the first core. Call `terminate()`
  first to switch cores or change `load()` options.
- **Direct `@ffmpeg/core` exports and types:**
  - `FFmpegCoreModule.exec()` and `ffprobe()` are now typed as
    `number | Promise<number>` (the JSPI build returns a `Promise`).
  - Internal Emscripten helpers (`setValue`, `getValue`, `UTF8ToString`,
    `stringToUTF8`, `stackSave`, `_malloc`, `_free`) are no longer exported
    from `@ffmpeg/core`; only `FS` and the core's own API remain exported.
- **Exit codes, timeouts, and errors:**
  - `exec()` and `ffprobe()` return FFmpeg's exit code: `0` on success, `1` on
    timeout, and otherwise a non-zero value (often a negative error code)
    instead of always `1`. `ffprobe()` now honors its `timeout` parameter.
  - A command that crashes/traps now rejects and unloads the instance instead
    of resolving or leaving corrupt memory behind.
  - Rejections from `@ffmpeg/ffmpeg` are now `Error` objects rather than strings.
  - `fetchFile()`, `toBlobURL()`, and `downloadWithProgress()` in `@ffmpeg/util`
    now reject on non-OK HTTP responses (such as 404) instead of returning the
    error page bytes.
- **Thread pool limit in `@ffmpeg/core-mt`:** `@ffmpeg/core-mt` allocates a
  fixed pool of 64 threads (`PTHREAD_POOL_SIZE=64`) and fails commands that
  require more rather than hanging. Because FFmpeg 9 spawns threads per demuxer,
  decoder, filter, encoder, and muxer, commands with many inputs or high thread
  counts can hit this limit; pass `load({ threads })` (defaults to
  `Math.min(navigator.hardwareConcurrency, 4)`) or `-threads 1` in FFmpeg args
  to stay within the pool.
- **Real-time timing flags (`-re`):** The cooperative ("green") pthreads in
  `@ffmpeg/core` and `@ffmpeg/core/jspi` skip sleeps ahead whenever all threads
  are blocked, so `-re` and similar timing flags do not wait in those cores.
- **Node.js 22 minimum:** All packages now require Node.js `>=22`. In Node.js,
  `fetchFile()` only reads local files when passed an explicit `file:` `URL`
  object (such as `pathToFileURL(path)`), not plain path or `file:` URL strings.

# Migrating from 0.11.x to 0.12+

As 0.12+ is not backward compatible with 0.11.x, below is a quick mapping
table to transform 0.11.x to 0.12+

<MuiThemeProvider>
    <TableContainer>
      <Table sx={{ minWidth: 650 }} aria-label="simple table">
        <TableHead>
          <TableRow>
            <TableCell align="center">0.11.x</TableCell>
            <TableCell align="center">0.12+</TableCell>
            <TableCell align="center">Note</TableCell>
          </TableRow>
        </TableHead>
        <TableBody>
          {[
            {"0.11.x": "import { createFFmpeg } from '@ffmpeg/ffmpeg'", "0.12+": "import { FFmpeg } from '@ffmpeg/ffmpeg'", note: ""},
            {"0.11.x": "createFFmpeg()", "0.12+": "new FFmpeg()", note: "argumens of createFFmpeg() is moved to ffmpeg.load()"},
            {"0.11.x": "await ffmpeg.load()", "0.12+": "await ffmpeg.load()", note: ""},
            {"0.11.x": "await ffmpeg.run(...args)", "0.12+": "await ffmpeg.exec([...args])", note: ""},
            {"0.11.x": "ffmpeg.FS.writeFile()", "0.12+": "await ffmpeg.writeFile()", note: ""},
            {"0.11.x": "ffmpeg.FS.readFile()", "0.12+": "await ffmpeg.readFile()", note: ""},
            {"0.11.x": "ffmpeg.exit()", "0.12+": "ffmpeg.terminate()", note: ""},
            {"0.11.x": "ffmpeg.setLogger()", "0.12+": "ffmpeg.on(\"log\", () => {})", note: ""},
            {"0.11.x": "ffmpeg.setProgress()", "0.12+": "ffmpeg.on(\"progress\", () => {})", note: ""},
            {"0.11.x": "import { fetchFile } from '@ffmpeg/ffmpeg'", "0.12+": "import { fetchFile } from '@ffmpeg/util'", note: ""},
           ].map((row) => (
            <TableRow
              key={row['0.11.x']}
            >
              <TableCell component="th" scope="row">
                {row['0.11.x']}
              </TableCell>
              <TableCell align="left">{row['0.12+']}</TableCell>
              <TableCell align="left">{row.note}</TableCell>
            </TableRow>
          ))}
        </TableBody>
      </Table>
    </TableContainer>
</MuiThemeProvider>
