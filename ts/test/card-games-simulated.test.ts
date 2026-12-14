import assert from "node:assert/strict";
import { execFile } from "node:child_process";
import { mkdtemp, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath, pathToFileURL } from "node:url";
import { promisify } from "node:util";
import { buildGame } from "../analysis/game-build.js";

// The card games on the simulator (docs/cards.md#in-the-simulator): each game's scenario.json, whose actions hold cards
// to stations through the hosts' own visits, played as `tet test` plays it, and its expectations.json checked.
const tet = fileURLToPath(new URL("../../../", import.meta.url));

interface Played {
  ok: boolean;
  failures: unknown[];
  actions: { type: string; card?: string; outcome?: string; refused?: string }[];
  changes: string[];
}

async function play(game: string): Promise<Played> {
  const { stdout } = await promisify(execFile)(process.execPath, [join(tet, "tooling/src/cli.mjs"), "test",
    join(tet, "ts/games", game), "--json"], { maxBuffer: 64 * 1024 * 1024 });
  return JSON.parse(stdout) as Played;
}

const visits = (played: Played) =>
  played.actions.filter(action => action.type === "present").map(action => `${action.card} ${action.outcome}`);

test("card trucks: a visit unloads and loads the truck, buys at North, and counts though nothing moves", async () => {
  const played = await play("card-trucks");
  assert.deepEqual(played.failures, []);
  assert.deepEqual(visits(played), ["Truck 1 Committed", "Truck 1 Committed", "Truck 2 Committed", "Truck 2 Committed"]);
  // North loads its 4 wares into Truck 1, whose buy then finds none; South takes the 4 as Truck 1 unloads, and has none
  // left to load. Truck 2 docks empty at the empty South, twice: its visits move nothing, and still count.
  assert.deepEqual(played.changes.filter(change => change.includes("North")),
    ["1 s, North: 0 docked 0 wares 4 received 0", "4 s, North: 0 docked 1 wares 0 received 0 card 18838586654721 done",
      "5 s, North: 0 docked 1 wares 0 received 0"]);
  assert.deepEqual(played.changes.filter(change => change.includes("South")).slice(-2),
    ["11 s, South: 0 docked 2 wares 0 received 4 card 18838586654722 done",
      "12 s, South: 0 docked 3 wares 0 received 4 card 18838586654722 done"]);
});

/**
 * The routing game's folder does not build on its own: its rg_box adapters import the box's screen from devices/. So
 * its scenario plays as `tet test` plays one, on the package built here.
 */
async function playRouting(): Promise<Played> {
  const out = await mkdtemp(join(tmpdir(), "tet-routing-simulated-"));
  try {
    const built = await buildGame(join(tet, "ts/games/routing-game/tsconfig.json"), out, { resourceLimit: 10_000_000 });
    const tool = (name: string) => import(pathToFileURL(join(tet, "tooling/src", name)).href);
    const { simulate } = await tool("engine.mjs"), { checkExpectations } = await tool("expectations.mjs");
    const file = async (name: string) => JSON.parse(await readFile(join(tet, "ts/games/routing-game", name), "utf8"));
    const result = await simulate(await readFile(join(out, "package.bin")), await file("scenario.json"), { game: built.metadata });
    const failures = [...result.failures, ...checkExpectations(result.frame, result.actions, await file("expectations.json"))];
    const changes = result.changes.map(({ time, device, shown }: { time: number; device: string; shown: string }) =>
      `${time / 1000} s, ${device}: ${shown}`);
    return { ok: failures.length === 0, failures, actions: result.actions, changes };
  } finally {
    await rm(out, { recursive: true, force: true });
  }
}

test("the routing game: blue cargo from A to B, red from B to C, and the round is won", async () => {
  const played = await playRouting();
  assert.deepEqual(played.failures, []);
  assert.deepEqual(visits(played), ["Blue truck Committed", "Blue truck Committed", "Red truck Committed",
    "Red truck Committed"]);
  assert.ok(played.changes.some(change => /, C: C sink .* WON$/.test(change)), played.changes.join("\n"));
});
