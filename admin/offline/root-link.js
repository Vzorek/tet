// A root at the end of a byte stream, for the admin's offline page, Studio and tet's tools: what RootProxy (src/root_wasm.cpp) needs of JavaScript.

const within = (promise, ms) => {
  let timer;
  return Promise.race([promise, new Promise((_, reject) => { timer = setTimeout(() => reject(new Error('Timed out')), ms); })]).finally(() => clearTimeout(timer));
};

class Link {
  chunks = [];
  size = 0;
  ended = false;
  wake = () => {};

  /// `streams`: `readable` and `writable`, of bytes, and `close`. `log` is given every line the root sends.
  constructor(streams, log) {
    this.streams = streams;
    this.reader = streams.readable.getReader();
    this.writer = streams.writable.getWriter();
    this.pump(log);
  }

  async pump(log) {
    const decoder = new TextDecoder();
    let line = '';
    try {
      for (;;) {
        const { value, done } = await this.reader.read();
        if (done) break;
        if (value.length) this.chunks.push(value);
        // Nobody reads between requests. What is left of a line is not to look like a whole one.
        if ((this.size += value.length) > 65536) { this.chunks = [Uint8Array.of(126)]; this.size = 1; }
        this.wake();
        if (!log) continue;
        const lines = (line + decoder.decode(value, { stream: true })).split('\n');
        line = lines.pop().slice(-8192);
        for (const text of lines) log(text.replace(/\r$/, ''));
      }
    } catch { /* it was unplugged */ }
    this.ended = true;
    this.wake();
  }

  async read(size, ms) {
    if (!this.chunks.length && !this.ended) await within(new Promise(resolve => { this.wake = resolve; }), ms);
    if (!this.chunks.length) throw new Error('Root disconnected');
    const [first] = this.chunks;
    if (first.length <= size) this.chunks.shift(); else this.chunks[0] = first.subarray(size);
    const got = first.subarray(0, size);
    this.size -= got.length;
    return got;
  }

  async write(bytes, ms) {
    await within(this.writer.write(bytes), ms);
    return bytes.length;
  }

  async close() {
    // One that was unplugged may never answer; but a port with a lock on it cannot be closed.
    await within(Promise.allSettled([this.reader.cancel(), this.writer.abort()]), 1000).catch(() => {});
    this.reader.releaseLock();
    this.writer.releaseLock();
    await within(this.streams.close(), 1000).catch(() => {});
  }
}

/// Opens a Web Serial port. Its control signals are left alone, as they can reset a board.
export async function openSerial(port) {
  await port.open({ baudRate: 115200, flowControl: 'none', bufferSize: 8192 });
  return { readable: port.readable, writable: port.writable, close: () => port.close() };
}

/// `create` makes the module root.js; `open` gives the streams of the root, anew when they end or fail; `same` is whether those are still the
/// ones wanted. One request at a time is answered, as the service does: with a `status` and a `body`; and one whose `signal` was aborted before
/// its turn never begins.
export async function rootOver(create, open, log, same = () => true) {
  let link = null, opening = null, last = Promise.resolve();
  const close = async () => { const old = link; link = null; await old?.close(); };
  const module = await create({ link: {
    alive: () => !!link && !link.ended && same(),
    open: async () => {
      await close();
      if (opening && !same()) { opening.then(streams => streams.close()).catch(() => {}); opening = null; }
      if (!opening) { const mine = opening = open(); mine.catch(() => { if (opening === mine) opening = null; }); }
      // The browser may be asking the person. Then the next try waits on, rather than have it ask again.
      const streams = await within(opening, 4000);
      opening = null;
      link = new Link(streams, log);
    },
    read: (size, ms) => link.read(size, ms),
    write: (bytes, ms) => link.write(bytes, ms),
  } });
  const run = async (form, signal) => {
    signal?.throwIfAborted();
    if (link && !same()) await close();
    const text = module.stringToNewUTF8(form);  // Too long for the stack.
    try { return JSON.parse(await module.ccall('root_execute', 'string', ['number'], [text], { async: true })); } finally { module._free(text); }
  };
  return { close, execute: (form, signal) => (last = last.catch(() => {}).then(() => run(form, signal))) };
}
