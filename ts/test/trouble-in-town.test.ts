import assert from "node:assert/strict";
import { execFile } from "node:child_process";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { promisify } from "node:util";

// Trouble in Town's scenario (ts/games/trouble-in-town/README.md), played as `tet test` plays it, with its
// expectations.json checked; and what the stations showed on the way.
const tet = fileURLToPath(new URL("../../../", import.meta.url));

interface Played { ok: boolean; failures: unknown[]; changes: string[] }

test("trouble in town: a station that missed a disaster drops what it made in it; its offline task counts once", async () => {
  const { stdout } = await promisify(execFile)(process.execPath, [join(tet, "tooling/src/cli.mjs"), "test",
    join(tet, "ts/games/trouble-in-town"), "--json"], { maxBuffer: 64 * 1024 * 1024 });
  const played = JSON.parse(stdout) as Played;
  assert.deepEqual(played.failures, []);
  const of = (device: string) => played.changes.filter(change => change.split(", ")[1]?.startsWith(device + ":"));

  // The Mill, out of reach from 8 s to 60 s, produced through the south's events (15 s to 40 s and 33 s to 45 s) and,
  // back, drops the three units it made in them; then it shows the alarm as the root ordered it.
  assert.ok(of("Mill").includes("52 s, Mill: alarm=1 supplies=5 clear"));
  assert.ok(of("Mill").includes("61 s, Mill: alarm=1 supplies=2 clear"));
  assert.ok(of("Mill").includes("66 s, Mill: alarm=0 supplies=3 clear"));
  // The Bakery, in the south and in reach, stopped at once, and stays stopped until the second event ends too.
  assert.ok(of("Bakery").includes("16 s, Bakery: alarm=0 supplies=1 disaster"));
  assert.ok(of("Bakery").includes("46 s, Bakery: alarm=0 supplies=1 clear"));
  assert.ok(!of("Bakery").some(change => /^4[1-5] s/.test(change)));
  // The board counts the Mill's task, made out of reach, once it hears it.
  assert.ok(of("Square").includes("67 s, Square: teams=2,1,0,0 alarm=0"));
});
