import assert from "node:assert/strict";
import { mkdtemp, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { basename, join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { runInNewContext } from "node:vm";
import { buildGame } from "../analysis/game-build.js";

const project = fileURLToPath(new URL("../../games/routing-game/tsconfig.json", import.meta.url));

test("the routing game builds for a full root in the default mode, with truck guests and a shared win", async () => {
  const out = await mkdtemp(join(tmpdir(), "tet-routing-"));
  try {
    // A generous solver budget makes every router result decisive.
    const result = await buildGame(project, out, { timeoutMs: 5000 });
    const errors = result.diagnostics.filter(d => d.category === ts.DiagnosticCategory.Error);
    assert.deepEqual(errors.map(d => ts.flattenDiagnosticMessageText(d.messageText, "\n")), []);
    // Classes by name: factory, organizer, sink, source, truck. Only routers and the root have adapters.
    assert.deepEqual(result.files.map(file => basename(file)).sort(), ["adapter-factory-generic.js",
      "adapter-factory-rg_box.js", "adapter-organizer-generic.js", "adapter-sink-generic.js", "adapter-sink-rg_box.js",
      "adapter-source-generic.js", "adapter-source-rg_box.js", "class-1.js", "class-2.js", "class-3.js", "class-4.js",
      "class-5.js", "package.bin"]);
    // No arm of the truck's visits is shadowed by the arms before it.
    assert.deepEqual(result.diagnostics.filter(d => d.code === 1019).map(d => d.messageText), []);

    // Package header: 'G', str16 name, u32 revision, u8 pause, u8 root, u8 abi, u32 hash, u16 key count. The package
    // fits the 64 KiB a device caches.
    const bytes = Buffer.from(await readFile(join(out, "package.bin")));
    assert.ok(bytes.length <= 64 * 1024, `package of ${bytes.length} B`);
    const name = bytes.readUInt16LE(1);
    assert.equal(bytes[1 + 2 + name + 4 + 1], 1, "needs a full root");
    assert.equal(bytes[1 + 2 + name + 4 + 2], 2, "played in LocalPlay: the default mode");
    // A router's letter (from its name), links, duration, capacity, four colours and five amounts; the game-wide duty;
    // a truck's colour (from the card's). The truck capacity is the declared max of a truck's load, not a key.
    assert.equal(bytes.readUInt16LE(1 + 2 + name + 4 + 3 + 4), 14);

    // The generated guards: `finish` is due at `start`'s recorded game time plus the setup's duration, and a crash
    // tests the bit of the truck's last router in the host's links.
    const source = await readFile(join(out, "class-4.js"), "utf8");
    assert.match(source, /n\.set\(\d+, n\.eventTime\(\)\); n\.add\(\d+, n\.read\(\d+\)\);/);
    const truck = await readFile(join(out, "class-5.js"), "utf8");
    assert.match(truck, /!n\.bit\(n\.read\(\d+, 2, 0\), n\.capture\(\d+, 0\)\)/);
    // The truck's visit is its one `enter` at each router class, an arm of its guards and match an event, tried in
    // order: at a source five, at a factory and the sink nine. The crash is arm 0. Each cargo leg moves as much as
    // fits, at most its data word. The arms' reads, 63 captures, fit a class's 64. Names stay off the device.
    assert.equal(truck.match(/api\.encounter\(\d+, 1, \d+\);/g)?.length, 23);
    assert.equal(truck.match(/api\.observe\(/g)?.length, 63);
    assert.match(truck, /api\.encounter\(19, 1, 0\);/);
    assert.doesNotMatch(truck, /enter_|enter\(/);
    assert.equal(truck.match(/api\.leg\(.*\);/g)?.length, 7);
    // The colour against the router's.
    assert.match(truck, /n\.read\(0\) === n\.capture\(\d+, 0\)/);

    // Only the truck, a guest, reads a router's neighborhood fields: the build advertises none of them, so the router
    // builds them as local (scope word 1).
    const factory = await readFile(join(out, "class-1.js"), "utf8");
    const scopes = [...factory.matchAll(/api\.field\(\[(\d+),(?:[^,\]]*,){8}(\d+),\d+,\d+\]\)/g)].map(match => Number(match[2]));
    assert.ok(scopes.length > 0);
    assert.ok(!scopes.includes(2), "no router field is advertised");
  } finally {
    await rm(out, { recursive: true, force: true });
  }
});

test("the routing game's rg_box adapters render the box screen and make only start", async () => {
  const out = await mkdtemp(join(tmpdir(), "tet-routing-rg-box-"));
  try {
    await buildGame(project, out, { timeoutMs: 5000 });

    // Execute a bundled device adapter at the runtime's binding boundary: the render envelope and the button inputs
    // must agree, pause and the popup included.
    type Render = (paused: boolean, now?: number, reason?: string, guestType?: string, guestId?: number,
      guestRefused?: string, guestClass?: number) => string;
    const load = async (file: string) => {
      let render!: Render;
      let input!: (name: string) => number[];
      const clock = { now: 0 };
      const values = new Map<number, number>();
      const lvars = new Map<number, number>();
      // The card on the reader after its visit: its scalar fields by index.
      const guest = new Map<number, number>();
      const context = {
        __mjaculusModules: { "tet-bayou": {
          read: (code: number) => values.get(code) ?? 0,
          lvar: (index: number) => lvars.get(index) ?? 0,
          gameTime: () => clock.now,
          guestRead: (index: number) => guest.get(index) ?? 0,
          renderer: (fn: Render) => { render = fn; },
          adapter: (fn: typeof input) => { input = fn; },
        } },
      };
      const code = await readFile(join(out, file), "utf8");
      const tables = JSON.parse(code.match(/var __tetClass = (.*);/m)![1]) as {
        state: Record<string, number[]>; info: Record<string, number[]>; events: Record<string, number[]>;
        lvars: Record<string, number[]>; environment: Record<string, number[]>;
        guests?: Record<string, [string, Record<string, number[]>]>;
      };
      runInNewContext(code, context);
      return { render, input, clock, values, lvars, tables, guest };
    };

    // Router A, a blue source of one unit every 2 s.
    const a = await load("adapter-source-rg_box.js");
    a.values.set(a.tables.info.outAmount[0], 1);
    a.values.set(a.tables.info.duration[0], 2000);
    a.values.set(a.tables.info.capacity[0], 20);
    a.values.set(a.tables.state.out[0], 2);
    const view = JSON.parse(a.render(false));
    assert.equal(view.rg_box, 1);
    assert.equal(view.title, "A / source");
    assert.equal(view.body, "blue: 0/20\nIdle\nCompleted: 0");
    assert.equal(view.card, undefined, "a tap is one visit, the card's onEnter decides it");
    assert.equal(view.status.label, "A");
    assert.equal(view.status.countdownSeconds, undefined);
    assert.deepEqual(view.buttons.primary, { label: "Start", enabled: true });
    assert.equal(view.popup, undefined);
    assert.equal(JSON.parse(a.render(true)).buttons.primary.enabled, false);
    assert.deepEqual(Array.from(a.input("primary")), [a.tables.events.start[0]]);
    assert.deepEqual(Array.from(a.input("tick")), [a.tables.events.start[0]]);

    // Details opens a modal popup without an event; Start beneath it does nothing until Close.
    assert.deepEqual(Array.from(a.input("secondary")), [], "secondary makes no event");
    const popup = JSON.parse(a.render(false)).popup;
    assert.equal(popup.title, "Process / source");
    assert.equal(popup.body, "Duration: 2s\nInput: none\nOutput: 1");
    assert.deepEqual(popup.buttons.back, { label: "Close", enabled: true });
    assert.deepEqual(Array.from(a.input("primary")), [], "primary makes no event");
    assert.deepEqual(Array.from(a.input("back")), [], "back makes no event");
    assert.equal(JSON.parse(a.render(false)).popup, undefined);

    // Running, the bar counts down to the rules' own due time of `finish`, which a restart keeps; nothing finishes by
    // hand, the rules schedule it. The completed runs are the class's GCounter.
    a.values.set(a.tables.state.busy[0], 1);
    a.values.set(a.tables.state.finish__due[0], 2500);
    a.clock.now = 500;
    assert.equal(JSON.parse(a.render(false)).status.countdownSeconds, 2);
    a.clock.now = 1600;
    const running = JSON.parse(a.render(false));
    assert.equal(running.status.countdownSeconds, 1);
    assert.deepEqual(running.buttons.primary, { label: "Running", enabled: false });
    assert.deepEqual(Array.from(a.input("primary")), [], "primary makes no event");
    assert.deepEqual(Array.from(a.input("tick")), [], "tick makes no event");
    a.lvars.set(a.tables.lvars.completed[0], 3);
    assert.match(JSON.parse(a.render(false)).body, /Completed: 3/);

    // A visit's outcome, once it is done: a crash (the visit left the truck crashed) asks for the error cue, a refused
    // visit the drop cue, a delivery the accept cue. Each visit's cue has its own id. The host's tables name the
    // truck's fields, by its class index.
    const [truckIndex, [truckName, truckFields]] = Object.entries(a.tables.guests!)[0];
    assert.equal(truckName, "truck");
    a.guest.set(truckFields.crashed[0], 1);
    const crash = JSON.parse(a.render(false, 0, "guestDone", "card", 7, undefined, Number(truckIndex)));
    assert.match(crash.body, /\nCrashed$/);
    assert.equal(crash.sound.cue, "error");
    assert.match(JSON.parse(a.render(false, 0, "changed", "card", 7, undefined, Number(truckIndex))).body, /\nCrashed$/,
      "shown while the card is on");
    assert.doesNotMatch(JSON.parse(a.render(false, 0, "changed")).body, /Crashed/, "gone once it left");
    const refused = JSON.parse(a.render(false, 0, "guestDone", "card", 7, "NotHosted"));
    assert.match(refused.body, /\nRefused$/);
    assert.equal(refused.sound.cue, "drop");
    a.guest.set(truckFields.crashed[0], 0);
    const delivered = JSON.parse(a.render(false, 0, "guestDone", "card", 7, undefined, Number(truckIndex)));
    assert.equal(delivered.sound.cue, "accept");
    assert.notEqual(delivered.sound.id, refused.sound.id);

    // The sink shows each input's stock against what a run needs, waits for them, and shows the organizer's win,
    // asking for the points cue.
    const sink = await load("adapter-sink-rg_box.js");
    sink.values.set(sink.tables.info.duration[0], 2000);
    sink.values.set(sink.tables.state.in1[0], 8);
    sink.values.set(sink.tables.info.in1Amount[0], 2);
    sink.values.set(sink.tables.state.stock1[0], 1);
    const waiting = JSON.parse(sink.render(false));
    assert.equal(waiting.title, "A / sink");
    assert.equal(waiting.body, "green: 1/2\nIdle\nCompleted: 0");
    assert.deepEqual(waiting.buttons.primary, { label: "Start", enabled: false });
    assert.deepEqual(Array.from(sink.input("tick")), [], "tick makes no event");
    sink.lvars.set(sink.tables.environment.won[0], 1);
    const won = JSON.parse(sink.render(false));
    assert.match(won.body, /\nWON$/);
    assert.deepEqual(won.sound, { cue: "points", id: "won" });
  } finally {
    await rm(out, { recursive: true, force: true });
  }
});
