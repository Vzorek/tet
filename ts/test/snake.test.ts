import assert from "node:assert/strict";
import { execFile } from "node:child_process";
import { mkdir, mkdtemp, readFile, rm } from "node:fs/promises";
import { basename, join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { promisify } from "node:util";
import { buildGame } from "../analysis/game-build.js";
import { formatDiagnostic } from "../analysis/project.js";
import { place, step, type Snake } from "../games/snake/snake.js";

// games/snake (its README.md): one Logic board, the root, plays alone, and the whole game is the game's rules on its
// local state. This builds it, runs the rules' moves on a ring as Tet keeps it, plays scenario.json on the simulator,
// and draws the board's LEDs from a state.
const tet = fileURLToPath(new URL("../../../", import.meta.url));
const project = join(tet, "ts/games/snake/tsconfig.json");
const scratch = () => mkdir(join(tet, ".cache"), { recursive: true }).then(() => mkdtemp(join(tet, ".cache/tet-snake-")));

/** A ring of capacity 100, as a rule's JS callback gets it: oldest first, appending to a full one drops the oldest. */
function ring(cells: number[]) {
  const items = [...cells];
  return {
    items,
    size: () => items.length, at: (i: number) => items[i], last: () => items[items.length - 1],
    has: (cell: number) => items.indexOf(cell) >= 0,
    append: (cell: number) => { items.push(cell); if (items.length > 100) items.shift(); },
    clear: () => { items.length = 0; },
  };
}

function snake(body: number[], fields: Partial<Omit<Snake, "body">> = {}) {
  const state = { body: ring(body), heading: 1, next: 1, food: 0, draw: 0, playing: 1, rounds: 1, score: 0, best: 0, ...fields };
  return state as typeof state & Snake;
}

test("snake builds as a partial-root package that the Logic board, the root, plays alone", async () => {
  const dir = await scratch();
  try {
    const result = await buildGame(project, dir);
    assert.deepEqual(result.diagnostics.filter(item => item.category === 1).map(item => formatDiagnostic(item)), []);
    assert.deepEqual(result.files.map(file => basename(file)).sort(), ["adapter-game-generic.js", "adapter-game-logic-v2.0.js", "adapter-game-logic-v2.1.js",
      "class-1.js", "package.bin", "setup-1.json"]);
    const bytes = Buffer.from(await readFile(join(dir, "package.bin")));
    assert.ok(bytes.length < 64 * 1024, "a package is at most 64 KB");
  } finally { await rm(dir, { recursive: true, force: true }); }
});

test("a step moves the body, eats and grows, and ends the round on a wall or the snake itself", () => {
  // On: the tail goes, the head comes, the way of the next move.
  const s = snake([42, 43, 44], { food: 99 });
  s.next = 2;
  assert.equal(step(s), true);
  assert.deepEqual(s.body.items, [43, 44, 54]);
  assert.equal(s.heading, 2);

  // Onto the food: one longer, a point, and a new food on a free cell.
  s.food = 64;
  assert.equal(step(s), true);
  assert.deepEqual(s.body.items, [43, 44, 54, 64]);
  assert.equal(s.score, 1);
  assert.ok(!s.body.has(s.food));

  // Into the cell the tail leaves in the same step: allowed.
  const loop = snake([43, 44, 54, 53], { heading: 3, next: 0, food: 99 });
  assert.equal(step(loop), true);
  assert.deepEqual(loop.body.items, [44, 54, 53, 43]);

  // Into itself: over; the body stays, the best keeps the score.
  const self = snake([42, 43, 44, 54, 53], { heading: 3, next: 0, food: 99, score: 2 });
  assert.equal(step(self), false);
  assert.deepEqual([self.playing, self.best], [0, 2]);
  assert.deepEqual(self.body.items, [42, 43, 44, 54, 53]);

  // Into the wall: over.
  const wall = snake([47, 48, 49], { food: 0 });
  assert.equal(step(wall), false);
  assert.equal(wall.playing, 0);
});

test("the food goes on the free cell a random number below the free cells counts to", () => {
  // The free cells from the top left, one less for each, until the number is zero there: cells 0 and 1 are taken.
  const s = snake([0, 1], { draw: 7 });
  const free = [...Array(100).keys()].filter(cell => cell > 1);
  for (let i = 0; i < 50; i++) {
    assert.equal(place(s), true);
    assert.ok(free.includes(s.food));
  }

  // The last free cell is the only pick; none free ends the round.
  const full = snake([...Array(99).keys()].map(cell => cell + 1));
  assert.equal(place(full), true);
  assert.equal(full.food, 0);
  // Head at 1, heading left onto the food at 0, the last free cell: the board is full, and the round is over.
  const none = snake([...[...Array(98).keys()].map(cell => cell + 2), 1], { food: 0, heading: 3, next: 3 });
  assert.equal(step(none), false);
  assert.deepEqual([none.score, none.playing], [1, 0]);
});

test("the simulator plays scenario.json: turns, meals, a crash into itself, a new round, a pause, a crash into a wall", async () => {
  const { stdout } = await promisify(execFile)(process.execPath, [join(tet, "tooling/src/cli.mjs"), "test",
    join(tet, "ts/games/snake"), "--json"], { maxBuffer: 64 * 1024 * 1024 });
  const result = JSON.parse(stdout) as { ok: boolean; failures: unknown[]; changes: string[] };
  assert.deepEqual(result.failures, []);
  // The game's state by time: the last line of what the generic screen shows.
  const at = new Map(result.changes.map(change => [change.slice(0, change.indexOf(" s,")), change.split("\n").pop()]));
  assert.equal(at.get("1.5"), "playing score 0 best 0 body 42,43,44 food 46");
  assert.equal(at.get("2"), "playing score 0 best 0 body 43,44,54 food 46");
  assert.equal(at.get("5"), "playing score 1 best 0 body 54,55,45,46 food 79");
  assert.equal(at.get("11"), "playing score 2 best 0 body 66,76,77,78,79 food 31");
  assert.equal(at.get("14"), "over score 2 best 2 body 77,78,79,69,68 food 31");
  assert.equal(at.get("15.5"), "playing score 0 best 2 body 42,43,44 food 40");
  assert.equal(at.get("18"), "paused score 0 best 2 body 44,45,46 food 40");
  assert.equal(at.get("21"), "playing score 0 best 2 body 45,46,47 food 40");
  assert.equal(at.get("24"), "over score 0 best 2 body 47,48,49 food 40");
});

type Colour = string;
const dark = "000000", green = "008c00", head = "8cff3c", apple = "ff0000", dead = "ff2800";

/** The built Logic adapter's source, built once: the same for both boards. */
let built: Promise<string> | undefined;
function logic() {
  built ??= scratch().then(async dir => {
    try {
      await buildGame(project, dir);
      const code = await readFile(join(dir, "adapter-game-logic-v2.0.js"), "utf8");
      assert.equal(await readFile(join(dir, "adapter-game-logic-v2.1.js"), "utf8"), code);
      return code;
    } finally { await rm(dir, { recursive: true, force: true }); }
  });
  return built;
}

/** What the board lights for a state given by hand, as the built Logic adapter draws it. */
async function leds(state: { body?: number[]; rounds: number; playing: number; score: number; food: number }, paused = false) {
  const field = (name: string) => name === "body" ? ring(state.body ?? []) : { get: () => (state as unknown as Record<string, number>)[name] };
  let render: (event: object, api: object, ctx: object, dt: number) => unknown = () => undefined;
  const api = {
    game: () => ({ state: { local: new Proxy({}, { get: (_, name: string) => field(name) }) }, params: {}, events: {},
      paused: { get: () => paused } }),
    adapter: () => {},
    renderer: (fn: typeof render, self: object) => { render = fn.bind(self); },
  };
  new Function("__mjaculusModules", await logic())({ "tet-bayou": api });
  // The strips as the render set them, `rrggbb` a LED.
  const display: Colour[] = Array(100).fill(""), status: Colour[] = Array(5).fill("");
  const hex = (colour: number) => colour.toString(16).padStart(6, "0");
  render({ kind: "changed" }, {
    display: { set: (x: number, y: number, colour: number) => { display[y * 10 + x] = hex(colour); } },
    status: { set: (i: number, colour: number) => { status[i] = hex(colour); } },
  }, {}, 0);
  return { display, status };
}

const lit = (display: Colour[], colour: Colour) => display.flatMap((c, i) => (c === colour ? [i] : []));

test("the Logic board draws the state: the snake, its head, the food, the score; orange-red once over; blue when paused", async () => {
  const before = await leds({ rounds: 0, playing: 0, score: 0, food: 0 });
  assert.equal(lit(before.display, green).length, 16);
  assert.deepEqual(before.status, [dark, dark, dark, dark, dark]);

  const playing = await leds({ body: [42, 43, 44], rounds: 1, playing: 1, score: 6, food: 56 });
  assert.deepEqual(lit(playing.display, green), [42, 43]);
  assert.deepEqual(lit(playing.display, head), [44]);
  assert.deepEqual(lit(playing.display, apple), [56]);
  assert.deepEqual(playing.status, ["ffc800", "00c800", "00c800", "00c800", "00c800"]);

  const over = await leds({ body: [47, 48, 49], rounds: 1, playing: 0, score: 0, food: 15 });
  assert.deepEqual(lit(over.display, dead), [47, 48, 49]);
  assert.deepEqual(lit(over.display, apple), []);

  assert.deepEqual((await leds({ body: [42, 43, 44], rounds: 1, playing: 1, score: 0, food: 56 }, true)).status,
    Array(5).fill("0000ff"));
});
