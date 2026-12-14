import assert from "node:assert/strict";
import { mkdtemp, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { basename, join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { runInNewContext } from "node:vm";
import { adapterGame } from "../analysis/adapter-core.js";
import { buildGame } from "../analysis/game-build.js";
import { beforeLate } from "./package-tail.js";

const project = fileURLToPath(new URL("../../games/routing-game/tsconfig.json", import.meta.url));

test("the routing game builds for a full root in the default mode, with truck guests and a shared win", async () => {
  const out = await mkdtemp(join(tmpdir(), "tet-routing-"));
  try {
    // A generous solver budget makes every router result decisive.
    const result = await buildGame(project, out, { resourceLimit: 10_000_000 });
    const errors = result.diagnostics.filter(d => d.category === ts.DiagnosticCategory.Error);
    assert.deepEqual(errors.map(d => ts.flattenDiagnosticMessageText(d.messageText, "\n")), []);
    // Classes by name: factory, sink, source, truck, then the game. Only routers and the root have adapters.
    assert.deepEqual(result.files.map(file => basename(file)).sort(), ["adapter-factory-generic.js",
      "adapter-factory-rg_box.js", "adapter-game-generic.js", "adapter-sink-generic.js", "adapter-sink-rg_box.js",
      "adapter-source-generic.js", "adapter-source-rg_box.js", "class-1.js", "class-2.js", "class-3.js", "class-4.js",
      "class-5.js", "package.bin", "setup-1.json"]);
    // No arm of the truck's visits is shadowed by the arms before it.
    assert.deepEqual(result.diagnostics.filter(d => d.code === 1020).map(d => d.messageText), []);

    // Package header: 'G', u16 format version, str16 name, u32 revision, u8 pause, u8 root, u32 hash, u16 key count.
    // The package fits the 64 KiB a device caches.
    const bytes = Buffer.from(await readFile(join(out, "package.bin")));
    assert.ok(bytes.length <= 64 * 1024, `package of ${bytes.length} B`);
    const name = bytes.readUInt16LE(3);
    assert.equal(bytes[1 + 2 + 2 + name + 4 + 1], 1, "needs a full root");
    // A router's letter (from its name), its place among the routers and its links (both worked out by the setup tool),
    // duration, capacity, four colours and five amounts; the game-wide duty, round and list of routers; a truck's colour
    // (from the card's). The truck capacity is the declared max of a truck's load, not a key. The network is no key:
    // the setup tool expands it into the routers' links.
    assert.equal(bytes.readUInt16LE(1 + 2 + 2 + name + 4 + 2 + 4), 17);
    // The schedule, the package's last bytes before the late setting: one step, a prepared pause at the game time of
    // the setup's round (docs/storage.md: action, clock, flags prepared and from a setup value, then the setup key).
    const head = beforeLate(bytes);
    assert.equal(head[head.length - 8], 1, "one step");
    assert.deepEqual([...head.subarray(head.length - 7, head.length - 4)], [1, 0, 1 | 2]);
    assert.notEqual(head.readUInt32LE(head.length - 4), 0, "the setup key of round");

    // The generated guards: `finish` is due at `start`'s recorded game time plus the setup's duration, and a crash
    // tests the bit of the truck's last router, the `where` of its log's last record, in the host's links. A visit
    // appends its record: the router, the game second, the load on arrival and the duty charged.
    const source = await readFile(join(out, "class-3.js"), "utf8");
    assert.match(source, /n\.set\(\d+, n\.eventTime\(\)\); n\.add\(\d+, n\.read\(\d+\)\);/);
    const truck = await readFile(join(out, "class-4.js"), "utf8");
    assert.match(truck, /!bit\(\(\(n\.read\(\d+, 2, 0\) >>> 0\) & 31\), n\.capture\(\d+, 0\)\)/);
    assert.match(truck, /n\.set\(0, n\.capture\(\d+, 0\) \+ Math\.min\(65535, Math\.floor\(n\.eventTime\(\) \/ 1000\)\) \* 32 \+ n\.read\(\d+\) \* 2097152 \+ n\.read\(\d+\) \* 16777216, 0\)/);
    // The truck's visit is its one `enter` at each router class, an arm of its guards and match an event, tried in
    // order: at a source five, at a factory and the sink nine. The crash is arm 0. Each cargo leg moves as much as
    // fits, at most its data word. The arms' reads, 63 captures, fit a class's 64. Names stay off the device.
    assert.equal(truck.match(/api\.encounter\(\d+, 1, \d+\);/g)?.length, 23);
    assert.equal(truck.match(/api\.observe\(/g)?.length, 63);
    assert.match(truck, /api\.encounter\(19, 1, 0\);/);
    assert.doesNotMatch(truck, /enter_|enter\(/);
    assert.equal(truck.match(/api\.leg\(.*\);/g)?.length, 10);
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
    await buildGame(project, out, { resourceLimit: 10_000_000 });

    // Execute a bundled device adapter at the runtime's binding boundary: the render envelope and the button inputs
    // must agree, pause and the popup included.
    type Render = (paused: boolean, now?: number, reason?: string, guestType?: string, guestId?: number,
      guestRefused?: string) => string;
    const load = async (file: string) => {
      let render!: Render;
      let input!: (name: string) => number[];
      const clock = { now: 0, left: undefined as number | undefined };
      const values = new Map<number, number>();
      const lvars = new Map<number, number>();
      const shared = new Map<number, number>();
      const context = {
        __mjaculusModules: { "tet-bayou": {
          game: (text: string) => adapterGame(text, { read: (code, kind) => (kind === 5 ? shared : values).get(code) ?? 0,
            lvar: index => lvars.get(index) ?? 0, gameTime: () => clock.now, gameLeft: () => clock.left }),
          renderer: (fn: Render) => { render = fn; },
          adapter: (on: Record<string, () => number[] | undefined>) => { input = name => on[name]?.() ?? []; },
        } },
      };
      const code = await readFile(join(out, file), "utf8");
      const tables: Record<string, Record<string, number[]>> = { state: {}, params: {}, events: {}, global: {} };
      for (const line of (JSON.parse(code.match(/var __tetClass = (.*);/m)![1]) as string).split("\n")) {
        const [part, name, ...entry] = line.split("\t");
        if (tables[part]) tables[part][name] = entry.map(Number);
      }
      runInNewContext(code, context);
      return { render, input, clock, values, lvars, shared, tables };
    };
    // Router A, a blue source of one unit every 2 s.
    const a = await load("adapter-source-rg_box.js");
    a.values.set(a.tables.params.outAmount[0], 1);
    a.values.set(a.tables.params.duration[0], 2000);
    a.values.set(a.tables.params.capacity[0], 20);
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
    // hand, the rules schedule it. The completed runs are the class's Sum.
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
    a.values.set(a.tables.state.completed[0], 3);
    assert.match(JSON.parse(a.render(false)).body, /Completed: 3/);

    // A visit's outcome, once it is done: a crash (the visit raised the router's crashes) asks for the error cue, a
    // refused visit the drop cue, a delivery the accept cue. Each visit's cue has its own id.
    a.values.set(a.tables.state.crashes[0], 1);
    const crash = JSON.parse(a.render(false, 0, "guestDone", "card", 7));
    assert.match(crash.body, /\nCrashed$/);
    assert.equal(crash.sound.cue, "error");
    assert.match(JSON.parse(a.render(false, 0, "changed", "card", 7)).body, /\nCrashed$/,
      "shown while the card is on");
    assert.doesNotMatch(JSON.parse(a.render(false, 0, "changed")).body, /Crashed/, "gone once it left");
    const refused = JSON.parse(a.render(false, 0, "guestDone", "card", 7, "NoEvent"));
    assert.match(refused.body, /\nRefused$/);
    assert.equal(refused.sound.cue, "drop");
    const delivered = JSON.parse(a.render(false, 0, "guestDone", "card", 7));
    assert.equal(delivered.sound.cue, "accept");
    assert.notEqual(delivered.sound.id, refused.sound.id);

    // The round: while it runs, the time left until the schedule's pause; once the game time reaches the game's round,
    // in seconds, a router that saw no win shows the loss.
    a.values.set(a.tables.params.round[0], 900);
    a.clock.left = 61_500;
    assert.match(JSON.parse(a.render(false, 0, "changed")).body, /\nLeft: 1:02$/);
    assert.doesNotMatch(JSON.parse(a.render(true, 0, "changed")).body, /Left/, "paused, no countdown");
    a.clock.left = undefined;
    a.clock.now = 900_000;
    assert.match(JSON.parse(a.render(true, 0, "changed")).body, /\nLost$/);

    // The sink shows each input's stock against what a run needs, waits for them, and shows the organizer's win,
    // asking for the points cue.
    const sink = await load("adapter-sink-rg_box.js");
    sink.values.set(sink.tables.params.duration[0], 2000);
    sink.values.set(sink.tables.state.in1[0], 8);
    sink.values.set(sink.tables.params.in1Amount[0], 2);
    sink.values.set(sink.tables.state.stock1[0], 1);
    const waiting = JSON.parse(sink.render(false));
    assert.equal(waiting.title, "A / sink");
    assert.equal(waiting.body, "green: 1/2\nIdle\nCompleted: 0");
    assert.deepEqual(waiting.buttons.primary, { label: "Start", enabled: false });
    assert.deepEqual(Array.from(sink.input("tick")), [], "tick makes no event");
    // won is only raised and tested with atLeast, so it is an LVar (docs/state.md#how-a-value-is-kept), kind 3.
    assert.equal(sink.tables.global.won[1], 3);
    sink.lvars.set(sink.tables.global.won[0], 1);
    const won = JSON.parse(sink.render(false));
    assert.match(won.body, /\nWON$/);
    assert.deepEqual(won.sound, { cue: "points", id: "won" });
    sink.values.set(sink.tables.params.round[0], 900);
    sink.clock.now = 900_000;
    assert.match(JSON.parse(sink.render(true)).body, /\nWON$/, "a won round stays won when its time runs out");
  } finally {
    await rm(out, { recursive: true, force: true });
  }
});

test("the routing game's copy of the rg_box screen helper is devices/rg_box/screen.js with its types", async () => {
  // The folder holds its own copy, so that `tet test` and `tet studio` open it alone (docs/screens.md).
  const devices = new URL("../../../devices/rg_box/", import.meta.url);
  const copy = await readFile(fileURLToPath(new URL("../../games/routing-game/rg-box-screen.ts", import.meta.url)), "utf8");
  const types = await readFile(fileURLToPath(new URL("screen.d.ts", devices)), "utf8");
  for (const declaration of types.match(/^export interface [^]*?^}$/gm)!)
    assert.ok(copy.includes(declaration), `the copy declares ${declaration.split("\n")[0]}`);

  const module = (text: string) => import("data:text/javascript," + encodeURIComponent(text)) as
    Promise<{ screen(view: object): string }>;
  const original = await import(new URL("screen.js", devices).href) as { screen(view: object): string };
  const copied = await module(ts.transpileModule(copy, { compilerOptions: { target: ts.ScriptTarget.ES2022,
    module: ts.ModuleKind.ESNext } }).outputText);
  const panel = { title: "t", body: "b", buttons: { primary: { label: "p", enabled: false }, back: { label: "x" } } };
  for (const view of [{}, { ...panel, card: [{ try: ["primary"], repeat: 2 }], sound: { cue: "points", id: "won" },
    status: { label: "A", countdownSeconds: 3 }, popup: panel, extra: 1 }])
    assert.equal(copied.screen(view), original.screen(view));
});
