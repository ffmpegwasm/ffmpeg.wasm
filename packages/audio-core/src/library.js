// How the core's threads reach the worker that loaded the module. "async"
// means the calling thread carries on at once.
addToLibrary({
  js_read__proxy: 'async',
  js_read__sig: 'viidpi',
  js_read: (id, slot, pos, data, size) => Module['host'].read(id, slot, pos, data, size),

  js_output__proxy: 'async',
  js_output__sig: 'viipi',
  js_output: (id, stream, data, size) => Module['host'].output(id, stream, data, size),

  js_event__proxy: 'async',
  js_event__sig: 'vii',
  js_event: (id, event) => Module['host'].event(id, event),
});
