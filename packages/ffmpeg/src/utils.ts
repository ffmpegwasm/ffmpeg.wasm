/**
 * Generate an unique message ID.
 */
export const getMessageID = (() => {
  let messageID = 0;
  return () => messageID++;
})();

// Only transfer standalone ArrayBuffers: transferring a subarray detaches the
// caller's whole parent buffer, and SharedArrayBuffers aren't transferable.
export const toTransferList = (data: unknown, transfer = true): Transferable[] =>
  transfer &&
  data instanceof Uint8Array &&
  data.buffer instanceof ArrayBuffer &&
  data.byteOffset === 0 &&
  data.byteLength === data.buffer.byteLength
    ? [data.buffer]
    : [];
