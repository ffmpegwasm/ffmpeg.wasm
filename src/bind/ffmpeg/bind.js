const DEFAULT_ARGS = ["./ffmpeg", "-nostdin", "-y"];
const DEFAULT_ARGS_FFPROBE = ["./ffprobe"];

Module["ret"] = -1;
Module["timeout"] = -1;
Module["abortFlag"] = null;
Module["logger"] = () => {};
Module["progress"] = () => {};

function print(message) {
  Module["logger"]({ type: "stdout", message });
}

function printErr(message) {
  Module["logger"]({ type: "stderr", message });
}

// Returns the exit code, or with the JSPI core a Promise of it. One command at
// a time: two JSPI commands would interleave in the same module.
function runCommand(fn, args) {
  if (Module["greenAborted"]) throw new WebAssembly.RuntimeError("ffmpeg-core aborted; reload core");
  if (Module["running"]) throw new Error("ffmpeg-core runs one command at a time; await the previous one");
  Module["running"] = true;
  const sp = stackSave();
  const cleanUp = () => {
    Module["running"] = false;
    stackRestore(sp);
  };
  let running;
  try {
    const argv = stackAlloc((args.length + 1) * 4);
    args.forEach((arg, i) => setValue(argv + i * 4, stringToUTF8OnStack(arg), "*"));
    setValue(argv + args.length * 4, 0, "*");
    running = fn(args.length, argv); // sets Module["ret"] (run.c)
  } catch (e) {
    cleanUp();
    throw e;
  }
  if (running instanceof Promise) {
    return new Promise((resolve, reject) => {
      let settled = false;
      const finish = (fn, val) => {
        if (settled) return;
        settled = true;
        Module["onGreenError"] = null;
        try { cleanUp(); } catch {}
        fn(val);
      };
      Module["onGreenError"] = (e) => finish(reject, e);
      running.then(
        () => finish(resolve, Module["ret"]),
        (e) => {
          Module["greenAborted"] = true;
          Module.greenResume?.clear();
          finish(reject, e);
        }
      );
    });
  }
  cleanUp();
  return Module["ret"];
}

function exec(...args) {
  return runCommand(_run_ffmpeg, [...DEFAULT_ARGS, ...args]);
}

function ffprobe(...args) {
  return runCommand(_run_ffprobe, [...DEFAULT_ARGS_FFPROBE, ...args]);
}

function setLogger(logger) {
  Module["logger"] = logger;
}

// Not named setTimeout: that would shadow the global inside the core (#611).
function setExecTimeout(timeout) {
  Module["timeout"] = timeout;
}

/** Most threads a codec or filter may use (default: min(cores, 4)). */
function setThreads(n) {
  _set_max_threads(n);
}

/** Stop the command once flag[0] becomes non-zero (an Int32Array on a SharedArrayBuffer). */
function setAbortFlag(flag) {
  Module["abortFlag"] = flag;
}

function setProgress(handler) {
  Module["progress"] = handler;
}

function receiveProgress(progress, time) {
  Module["progress"]({ progress, time });
}

/**
 * Stop the workers that run FFmpeg's threads. The core can't run commands
 * afterwards; drop it to free its memory.
 */
function terminateThreads() {
  if (typeof PThread !== "undefined") PThread.terminateAllThreads(); // only @ffmpeg/core-mt has workers
}

function reset() {
  Module["ret"] = -1;
  Module["timeout"] = -1;
  Module["abortFlag"] = null;
}

/**
 * ffmpeg-core.wasm is expected next to ffmpeg-core.js. When it lives
 * elsewhere (e.g. a Blob URL), @ffmpeg/ffmpeg passes its URL in the hash of
 * mainScriptUrlOrBlob, the script URL pthread workers are started from:
 *
 *   http://example.com/ffmpeg-core.js#{btoa(JSON.stringify({ wasmURL: "..." }))}
 */
function _locateFile(path, prefix) {
  const mainScriptUrlOrBlob = Module["mainScriptUrlOrBlob"];
  if (typeof mainScriptUrlOrBlob === "string" && path.endsWith(".wasm")) {
    const idx = mainScriptUrlOrBlob.lastIndexOf("#");
    if (idx !== -1) {
      const { wasmURL } = JSON.parse(atob(mainScriptUrlOrBlob.slice(idx + 1)));
      if (wasmURL) return wasmURL;
    }
  }
  return prefix + path;
}

Module["print"] = print;
Module["printErr"] = printErr;
Module["locateFile"] = _locateFile;

Module["exec"] = exec;
Module["ffprobe"] = ffprobe;
Module["setLogger"] = setLogger;
Module["setTimeout"] = setExecTimeout;
Module["setProgress"] = setProgress;
Module["setAbortFlag"] = setAbortFlag;
Module["setThreads"] = setThreads;
Module["reset"] = reset;
Module["terminateThreads"] = terminateThreads;
Module["receiveProgress"] = receiveProgress;
