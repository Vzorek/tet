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
            result = JSON.parse(core.ccall('admin_execute', 'string', ['string', 'string'], [read.result ?? '', command]));
            if (result.status === 200 && result.changed) store.put(result.snapshot, 'state');
            delete result.snapshot;
          } catch (error) {
            failure = error;
            try { tx.abort(); } catch { reject(error); } // It may already have aborted.
          }
        };
      });
    },
    close() { db.close(); },
  };
}
