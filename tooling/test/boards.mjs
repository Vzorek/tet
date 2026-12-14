// Simulated boards at simulated serial ports, for the tests of the admin's side of `tet` (tooling/src/admin.mjs).
import { Duplex } from "node:stream";

/// A board at a serial port, answering its console as the firmware does: as an ordinary device, the root, a gateway, or
/// a gateway that also plays (`plays`), which answers the gateway's lines and is an ordinary device otherwise.
export class Board {
  constructor(mac, { root = 0, capability = "partial", gateway = false, plays = false, session = "00000000" } = {}) {
    Object.assign(this, { mac, root, capability, gateway, plays, session, heard: [], port: null });
  }

  say(text) {
    this.port?.say(text + "\r\n");
  }

  hear(line) {
    this.heard.push(line);
    const verb = line.split(" ")[0];
    if (this.gateway) {
      if (verb === "hb") return this.say(`TET OK hb ${this.mac} semaphore 1f4 8 0 0 0 ${this.plays ? 2 : 1}`);
      if (verb === "tx") return this.say("TET OK tx 8");
      if (/^gateway [012]$/.test(line)) {
        this.say("TET OK gateway 0");
        this.gateway = line !== "gateway 0";
        this.plays = line === "gateway 2";
        return this.say(`TET READY ${this.mac} root=${this.gateway ? 0 : this.root} reset=1 radio=20`);
      }
      if (this.plays && verb === "root") return this.say("TET ERROR root: this board plays beside a root on a computer (gateway 0 ends it)");
      if (verb === "status" && !this.plays)
        return this.say(`TET STATUS mac=${this.mac} root=0 gateway=1 computer=1 received=0 free=8 dropped=0`);
      if (!this.plays) return this.say(`TET ERROR ${verb}: this board is the radio of a root on a computer (gateway 0 ends it)`);
    }
    if (verb === "status")
      return this.say(
        `TET STATUS mac=${this.mac} root=${this.gateway ? 0 : this.root} capability=${this.capability} seq=0 session=${this.session} ` +
          `setup=0000 game=0000000000000000 running=0 started=0 provisioning=0 error=none ` +
          `${this.gateway ? "gateway=2 computer=1 free=8 dropped=0 " : ""}problem="" warning=""`,
      );
    // A correction of the root (docs/console.md): its number.
    if (this.root && ["correct", "share", "conflicts"].includes(verb)) return this.say(`TET OK ${verb} 1`);
    if (line === "root 1 now") {
      this.root = 1;
      return this.say("TET ROLE root=1\nTET OK root 1");
    }
    if (line === "gateway 1" || line === "gateway 2") {
      this.say("TET OK gateway 0");
      this.gateway = true;
      this.plays = line === "gateway 2";
      return this.say(`TET READY ${this.mac} root=0 ${this.plays ? "" : "gateway=1 "}reset=1 radio=20`);
    }
    this.say(`TET ERROR ${verb}: unknown command`);
  }
}

/// `SerialPort` of the `serialport` package, for the boards in `boards`, by path. Those at a path in `unlisted` can be opened, but the
/// list of ports leaves them out, as a system does with a port that is not a USB device of its own, such as a lease of a remote one.
export function serial(boards, { unlisted = [] } = {}) {
  class Port extends Duplex {
    constructor({ path }) {
      super();
      this.path = path;
      this.isOpen = false;
      this.pending = "";
    }
    static list = async () => [
      ...Object.keys(boards).filter((path) => !unlisted.includes(path)).map((path) => ({ path, vendorId: "303a" })),
      { path: "/simulated/ttyS0" },
    ];
    open(done) {
      const board = boards[this.path];
      if (!board || board.port) return queueMicrotask(() => done(Error("Cannot open " + this.path)));
      this.board = board;
      board.port = this;
      this.isOpen = true;
      queueMicrotask(() => done(null));
    }
    close(done) {
      if (this.isOpen) {
        this.isOpen = false;
        this.board.port = null;
        this.push(null);
        this.emit("close");
      }
      done?.(null);
    }
    say(text) {
      if (this.isOpen) this.push(Buffer.from(text));
    }
    _read() {}
    _write(chunk, encoding, done) {
      const lines = (this.pending + chunk.toString()).split("\n");
      this.pending = lines.pop();
      for (const line of lines) setTimeout(() => this.isOpen && this.board.hear(line), 1);
      done();
    }
  }
  return { SerialPort: Port };
}
