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
    // order: at a source five, at a factory and the sink nine. The crash is arm 0. Each cargo transaction moves as much
    // as fits: the router answers how many, which the truck's request writes. The arms' reads are 63 captures; with the
    // cargo's request and accept check, 28 more, they fit a class's 96. Names stay off the device.
    assert.equal(truck.match(/api\.encounter\(\d+, 1, \d+\);/g)?.length, 23);
    assert.equal(truck.match(/api\.observe\(/g)?.length, 63);
    assert.match(truck, /api\.encounter\(19, 1, 0\);/);
    assert.doesNotMatch(truck, /enter_|enter\(/);
    assert.equal(truck.match(/api\.transaction\(/g)?.length, 10);
    assert.equal(truck.match(/api\.transactionData\(\d+, 1, 0, \d+, 1, 2/g)?.length, 7, "each cargo's answer, how many");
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

    // Execute a bundled device adapter at the runtime's binding boundary: what its render sets on the screen and the
    // button inputs must agree, pause and the popup included. A render's calls make a view of the screen, and its
    // sounds.
    interface Button { label: string; enabled: boolean }
    interface View {
      title?: string; body?: string; status?: { label: string; countdownSeconds?: number };
      buttons: Record<string, Button>; popup?: { title: string; body: string; buttons: Record<string, Button> };
      sounds: string[]; next?: unknown;
    }
    type Event = { kind: string; guest?: { type: string; id?: number; refused?: string } };
    const load = async (file: string) => {
      let draw!: (event: Event, api: object, ctx: object, dt: number) => unknown;
      let ctx: object = {};
      let input!: (name: string) => number[];
      let paused = false;
      let guest: Event["guest"];
      const render = (pause: boolean, event: Event = { kind: "changed" }, on?: Event["guest"]): View => {
        paused = pause;
        guest = on ?? event.guest;
        const view: View = { buttons: {}, sounds: [] };
        const button = (slot: string, label: string, enabled?: boolean) => ({ [slot]: { label, enabled: enabled ?? true } });
        const screen = {
          title: (text: string) => { view.title = text; },
          body: (text: string) => { view.body = text; },
          status: (label: string, countdownSeconds?: number) => { view.status = { label, countdownSeconds }; },
          button: (slot: string, label: string, enabled?: boolean) => { Object.assign(view.buttons, button(slot, label, enabled)); },
          popup: (title: string, body: string) => { view.popup = { title, body, buttons: {} }; },
          popupButton: (slot: string, label: string, enabled?: boolean) => {
            Object.assign(view.popup!.buttons, button(slot, label, enabled));
          },
          closePopup: () => { view.popup = undefined; },
        };
        view.next = draw(event, { screen, playSound: (name: string) => { view.sounds.push(name); } }, ctx, 0);
        return view;
      };
      const clock = { now: 0, left: undefined as number | undefined };
      const values = new Map<number, number>();
      const lvars = new Map<number, number>();
      const shared = new Map<number, number>();
      const context = {
        __mjaculusModules: { "tet-bayou": {
          game: (text: string) => adapterGame(text, { read: (code, kind) => (kind === 5 ? shared : values).get(code) ?? 0,
            lvar: index => lvars.get(index) ?? 0, gameTime: () => clock.now, gameLeft: () => clock.left,
            paused: () => paused, guest: () => guest }),
          renderer: (fn: typeof draw, _self: object, context: object) => { draw = fn; ctx = context; },
          adapter: (on: Record<string, (now: number, parameters: object, ctx: object) => number[] | undefined>) => {
            input = name => on[name]?.(0, {}, ctx) ?? [];
          },
        } },
      };
      const code = await readFile(join(out, file), "utf8");
      // The device's state of every group by name in `state`, the class's and the game's `global` also in `global`.
      const tables: Record<string, Record<string, number[]>> = { state: {}, params: {}, events: {}, global: {}, scheduled: {} };
      for (const line of (JSON.parse(code.match(/var __tetClass = (.*);/m)![1]) as string).split("\n")) {
        const [part, name, ...entry] = line.split("\t");
        if (part === "local" || part === "neighborhood" || part === "global") tables.state[name] = entry.map(Number);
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
    const view = a.render(false);
    assert.equal(view.title, "A / source");
    assert.equal(view.body, "blue: 0/20\nIdle\nCompleted: 0");
    assert.equal(view.status!.label, "A");
    assert.equal(view.status!.countdownSeconds, undefined);
    assert.deepEqual(view.buttons.primary, { label: "Start", enabled: true });
    assert.equal(view.popup, undefined);
    assert.equal(view.next, undefined, "idle, it asks for no frame");
    assert.equal((a.render(true)).buttons.primary.enabled, false);
    assert.deepEqual(Array.from(a.input("primary")), [a.tables.events.start[0]]);
    assert.deepEqual(Array.from(a.input("tick")), [a.tables.events.start[0]]);

    // Details opens a modal popup without an event; Start beneath it does nothing until Close.
    assert.deepEqual(Array.from(a.input("secondary")), [], "secondary makes no event");
    const popup = (a.render(false)).popup;
    assert.equal(popup!.title, "Process / source");
    assert.equal(popup!.body, "Duration: 2s\nInput: none\nOutput: 1");
    assert.deepEqual(popup!.buttons.back, { label: "Close", enabled: true });
    assert.deepEqual(Array.from(a.input("primary")), [], "primary makes no event");
    assert.deepEqual(Array.from(a.input("back")), [], "back makes no event");
    assert.equal((a.render(false)).popup, undefined);

    // Running, the bar counts down to the rules' own due time of `finish`, which a restart keeps; nothing finishes by
    // hand, the rules schedule it. The completed runs are the class's Sum.
    a.values.set(a.tables.state.busy[0], 1);
    a.values.set(a.tables.scheduled.finish[0], 2500);
    a.clock.now = 500;
    assert.equal((a.render(false)).status!.countdownSeconds, 2);
    a.clock.now = 1600;
    const running = (a.render(false));
    assert.equal(running.status!.countdownSeconds, 1);
    assert.equal(running.next, 1000, "running, a frame a second");
    assert.deepEqual(running.buttons.primary, { label: "Running", enabled: false });
    assert.deepEqual(Array.from(a.input("primary")), [], "primary makes no event");
    assert.deepEqual(Array.from(a.input("tick")), [], "tick makes no event");
    a.values.set(a.tables.state.completed[0], 3);
    assert.match(a.render(false).body!, /Completed: 3/);

    // A visit's outcome, once it is done: a crash (the visit raised the router's crashes) plays the error cue, a
    // refused visit the drop cue, a delivery the accept cue, once each.
    a.values.set(a.tables.state.crashes[0], 1);
    const card = { type: "card", id: 7 };
    const crash = a.render(false, { kind: "guestDone", guest: card });
    assert.match(crash.body!, /\nCrashed$/);
    assert.deepEqual(crash.sounds, ["error"]);
    const still = a.render(false, { kind: "changed" }, card);
    assert.match(still.body!, /\nCrashed$/, "shown while the card is on");
    assert.deepEqual(still.sounds, [], "played once");
    assert.doesNotMatch(a.render(false).body!, /Crashed/, "gone once it left");
    const refused = a.render(false, { kind: "guestDone", guest: { ...card, refused: "NoEvent" } });
    assert.match(refused.body!, /\nRefused$/);
    assert.deepEqual(refused.sounds, ["drop"]);
    assert.deepEqual(a.render(false, { kind: "guestDone", guest: card }).sounds, ["accept"]);

    // The round: while it runs, the time left until the schedule's pause; once the game time reaches the game's round,
    // in seconds, a router that saw no win shows the loss.
    a.values.set(a.tables.params.round[0], 900);
    a.clock.left = 61_500;
    assert.match(a.render(false).body!, /\nLeft: 1:02$/);
    assert.doesNotMatch(a.render(true).body!, /Left/, "paused, no countdown");
    a.clock.left = undefined;
    a.clock.now = 900_000;
    assert.match(a.render(true).body!, /\nLost$/);

    // The sink shows each input's stock against what a run needs, waits for them, and shows the organizer's win,
    // playing the points cue.
    const sink = await load("adapter-sink-rg_box.js");
    sink.values.set(sink.tables.params.duration[0], 2000);
    sink.values.set(sink.tables.state.in1[0], 8);
    sink.values.set(sink.tables.params.in1Amount[0], 2);
    sink.values.set(sink.tables.state.stock1[0], 1);
    const waiting = (sink.render(false));
    assert.equal(waiting.title, "A / sink");
    assert.equal(waiting.body, "green: 1/2\nIdle\nCompleted: 0");
    assert.deepEqual(waiting.buttons.primary, { label: "Start", enabled: false });
    assert.deepEqual(Array.from(sink.input("tick")), [], "tick makes no event");
    // won is only raised and tested with atLeast, so it is an LVar (docs/state.md#how-a-value-is-kept), kind 4, a Flag.
    assert.equal(sink.tables.global.won[1], 4);
    sink.lvars.set(sink.tables.global.won[0], 1);
    const won = (sink.render(false));
    assert.match(won.body!, /\nWON$/);
    assert.deepEqual(won.sounds, ["points"]);
    assert.deepEqual(sink.render(false).sounds, [], "the win's cue plays once");
    sink.values.set(sink.tables.params.round[0], 900);
    sink.clock.now = 900_000;
    assert.match(sink.render(true).body!, /\nWON$/, "a won round stays won when its time runs out");
  } finally {
    await rm(out, { recursive: true, force: true });
  }
});

