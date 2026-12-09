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
    assert.deepEqual(result.files.map(file => basename(file)).sort(), ["adapter-organizer-generic.js",
      "adapter-router-generic.js", "adapter-router-rg_box.js", "adapter-truck-generic.js", "adapter-truck-rg_box.js",
      "class-1.js", "class-2.js", "class-3.js", "invariants.js", "package.bin"]);

    // Package header: 'G', str16 name, u32 revision, u8 pause, u8 root, u8 abi, u32 hash, u16 key count.
    const bytes = Buffer.from(await readFile(join(out, "package.bin")));
    const name = bytes.readUInt16LE(1);
    assert.equal(bytes[1 + 2 + name + 4 + 1], 1, "needs a full root");
    assert.equal(bytes[1 + 2 + name + 4 + 2], 2, "played in LocalPlay: the default mode");
    // A router's letter, links, duration, four colours and their amounts, storage capacity and the duty; a truck's
    // colour. The truck capacity is the declared max of a truck's load, not a key.
    assert.equal(bytes.readUInt16LE(1 + 2 + name + 4 + 3 + 4), 14);

    // Each router is the only writer of its state in the default mode: replay keeps every declared bound, and nothing
    // reorders a router's records, so stability is not asked.
    const verification = new Map(result.verification!.map(entry => [entry.operation, entry]));
    for (const operation of ["start", "finish", "win", "hear"]) {
      assert.equal(verification.get(operation)!.invariantPreservation.status, "proven", operation);
    }

    // The generated guards: `finish` is due at `start`'s recorded game time plus the setup's duration, and a hop tests
    // the bit of the truck's last router in the host's links.
    const router = await readFile(join(out, "class-2.js"), "utf8");
    assert.match(router, /n\.set\(\d+, n\.eventTime\(\)\); n\.add\(\d+, n\.read\(\d+\)\);/);
    const truck = await readFile(join(out, "class-3.js"), "utf8");
    assert.match(truck, />>> n\.read\(\d+, 2, 0\)\) & 1\) === 1/);
    // The truck's visit is its onEnter: thirteen, one per arrival and cargo, whose guards exclude each other. Each
    // cargo leg moves as much as fits, at most its data word: unloads from the truck's load, the load into it.
    assert.equal(truck.match(/api\.encounter\(\d+, 1, \d+\);/g)?.length, 13);
    assert.deepEqual(truck.match(/api\.leg\(.*\);/g), ["api.leg(1, 1, 2, 0, 0, 1, 1);", "api.leg(2, 1, 2, 0, 1, 1, 1);",
      "api.leg(3, 1, 2, 0, 1, 1, 1);", "api.leg(4, 1, 2, 0, 1, 1, 1);"]);
    assert.match(truck, /n\.start\(1, n\.capture\(1, 0\), \[1000\]\);/);
    // A number field's is and isNot: the colour against the router's.
    assert.match(truck, /n\.read\(0\) === n\.capture\(\d+, 0\)/);
    assert.match(truck, /n\.read\(0\) !== n\.capture\(\d+, 0\)/);

    // Only the truck, a guest, reads a router's neighborhood fields: the build advertises none of them, so the router
    // builds them as local (scope word 1).
    const scopes = [...router.matchAll(/api\.field\(\[(\d+),(?:[^,\]]*,){8}(\d+),\d+,\d+\]\)/g)].map(match => Number(match[2]));
    assert.equal(scopes.length, 21);
    assert.ok(!scopes.includes(2), "no router field is advertised");

    // A truck's visits are final on its card; the verifier leaves them unverified (GAME1003).
    for (const operation of ["crash", "first", "firstLoad", "hop", "hopLoad", "hopUnload1", "stay", "stayLoad"]) {
      assert.equal(verification.get(operation)!.preconditionStability.status, "unknown", operation);
    }
  } finally {
    await rm(out, { recursive: true, force: true });
  }
});

test("the routing game's rg_box router adapter renders the box screen and makes only start", async () => {
  const out = await mkdtemp(join(tmpdir(), "tet-routing-rg-box-"));
  try {
    await buildGame(project, out, { timeoutMs: 5000 });

    // Execute the bundled device adapter at the runtime's binding boundary: the render envelope and the button inputs
    // must agree, pause and the popup included.
    let render!: (paused: boolean) => string;
    let input!: (name: string) => number[];
    let now = 0;
    const values = new Map<number, number>();
    const context = {
      __mjaculusModules: { "tet-bayou": {
        read: (code: number) => values.get(code) ?? 0,
        gameTime: () => now,
        renderer: (fn: typeof render) => { render = fn; },
        adapter: (fn: typeof input) => { input = fn; },
      } },
    };
    const code = await readFile(join(out, "adapter-router-rg_box.js"), "utf8");
    const tables = JSON.parse(code.match(/var __tetClass = (.*);/m)![1]) as {
      state: Record<string, number[]>; info: Record<string, number[]>; events: Record<string, number[]>;
    };
    runInNewContext(code, context);
    // Router A, a blue source of one unit every 2 s.
    values.set(tables.info.outAmount[0], 1);
    values.set(tables.info.duration[0], 2000);
    values.set(tables.info.capacity[0], 20);
    values.set(tables.state.out[0], 2);
    const view = JSON.parse(render(false));
    assert.equal(view.rg_box, 1);
    assert.equal(view.title, "A / source");
    assert.equal(view.body, "blue: 0/20\nIdle\nCompleted: 0");
    assert.equal(view.card, undefined, "a tap is one visit, the card's onEnter decides it");
    assert.equal(view.status.label, "A");
    assert.equal(view.status.countdownSeconds, undefined);
    assert.deepEqual(view.buttons.primary, { label: "Start", enabled: true });
    assert.equal(view.popup, undefined);
    assert.equal(JSON.parse(render(true)).buttons.primary.enabled, false);
    assert.deepEqual(Array.from(input("primary")), [tables.events.start[0]]);
    assert.deepEqual(Array.from(input("tick")), [tables.events.start[0]]);

    // Details opens a modal popup without an event; Start beneath it does nothing until Close.
    assert.deepEqual(Array.from(input("secondary")), [], "secondary makes no event");
    const popup = JSON.parse(render(false)).popup;
    assert.equal(popup.title, "Process / source");
    assert.equal(popup.body, "Duration: 2s\nInput: 0 + 0 + 0\nOutput: 1");
    assert.deepEqual(popup.buttons.back, { label: "Close", enabled: true });
    assert.deepEqual(Array.from(input("primary")), [], "primary makes no event");
    assert.deepEqual(Array.from(input("back")), [], "back makes no event");
    assert.equal(JSON.parse(render(false)).popup, undefined);

    // Running, the bar counts down from when the box saw it start; nothing finishes by hand, the rules schedule it.
    values.set(tables.state.busy[0], 1);
    now = 500;
    assert.equal(JSON.parse(render(false)).status.countdownSeconds, 2);
    now = 1600;
    const running = JSON.parse(render(false));
    assert.equal(running.status.countdownSeconds, 1);
    assert.deepEqual(running.buttons.primary, { label: "Running", enabled: false });
    assert.deepEqual(Array.from(input("primary")), [], "primary makes no event");
    assert.deepEqual(Array.from(input("tick")), [], "tick makes no event");
    assert.equal(tables.events.finish.length, 2, "finish exists, but only as the rules' scheduled event");

    // A factory waits for its inputs; every router shows the win and asks for the points cue.
    values.set(tables.state.busy[0], 0);
    values.set(tables.state.in1[0], 8);
    values.set(tables.info.in1Amount[0], 2);
    values.set(tables.state.stock1[0], 1);
    assert.deepEqual(JSON.parse(render(false)).buttons.primary, { label: "Start", enabled: false });
    assert.deepEqual(Array.from(input("tick")), [], "tick makes no event");
    values.set(tables.state.won[0], 1);
    const won = JSON.parse(render(false));
    assert.equal(won.title, "A / factory");
    assert.match(won.body, /\nWON$/);
    assert.deepEqual(won.sound, { cue: "points", id: "won" });
  } finally {
    await rm(out, { recursive: true, force: true });
  }
});
