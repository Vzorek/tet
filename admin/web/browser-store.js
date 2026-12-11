// Browser adapter: one read/execute/write IndexedDB transaction, including cross-tab serialization.
export async function openBrowserStore() {
  const { default: createCore } = await import('./core.js');
  const core = await createCore();
  const db = await new Promise((resolve, reject) => {
    const request = indexedDB.open('bricks-admin-v1', 1);
    request.onupgradeneeded = () => request.result.createObjectStore('workspace');
    request.onsuccess = () => resolve(request.result);
    request.onerror = () => reject(request.error);
    request.onblocked = () => reject(new Error('Close other admin tabs before upgrading storage.'));
  });
  db.onversionchange = () => db.close();
  return {
    execute(command) {
      return new Promise((resolve, reject) => {
        const tx = db.transaction('workspace', 'readwrite', { durability: 'strict' });
        const store = tx.objectStore('workspace');
        let result, failure;
        tx.oncomplete = () => resolve(result);
        tx.onabort = () => reject(failure || tx.error || new Error('Browser storage transaction failed'));
        tx.onerror = () => {};
        const read = store.get('state');
        read.onsuccess = () => {
          try {
            if (read.result !== undefined && (typeof read.result !== 'string' || read.result.length === 0)) throw new Error('Invalid stored workspace');
            result = JSON.parse(execute(core, read.result ?? '', command));
            if (result.status === 200 && result.changed) store.put(result.snapshot, 'state');
            delete result.snapshot;
          } catch (error) {
            failure = error;
            try { tx.abort(); } catch { reject(error); } // It may already have aborted.
          }
        };
      });
    },
    /// The whole workspace as text.
    read() {
      return new Promise((resolve, reject) => {
        const read = db.transaction('workspace').objectStore('workspace').get('state');
        read.onsuccess = () => resolve(read.result ?? '');
        read.onerror = () => reject(read.error);
      });
    },
    /// Takes such a text in place of what there is, if the core can read it.
    replace(snapshot) {
      return new Promise((resolve, reject) => {
        const { status, error } = snapshot ? JSON.parse(execute(core, snapshot, 'op=list')) : { error: 'Empty' };
        if (status !== 200) throw new Error(error);
        const tx = db.transaction('workspace', 'readwrite', { durability: 'strict' });
        tx.objectStore('workspace').put(snapshot, 'state');
        tx.oncomplete = () => resolve();
        tx.onabort = () => reject(tx.error);
      });
    },
    close() { db.close(); },
  };
}

// ccall's 'string' arguments are copied onto the 64 KiB Emscripten stack; a snapshot (up to
// 256 KiB of hex) and a command (up to 72 KiB) overflow it and corrupt memory. Copy them to
// the heap instead and free them after the call.
export function execute(core, snapshot, command) {
  const heap = text => {
    const size = core.lengthBytesUTF8(text) + 1;
    const pointer = core._malloc(size);
    if (!pointer) throw new Error('Out of memory for the workspace');
    core.stringToUTF8(text, pointer, size);
    return pointer;
  };
  const snapshotPointer = heap(snapshot);
  try {
    const commandPointer = heap(command);
    try {
      return core.UTF8ToString(core._admin_execute(snapshotPointer, commandPointer));
    } finally {
      core._free(commandPointer);
    }
  } finally {
    core._free(snapshotPointer);
  }
}
