import assert from "node:assert/strict";
import { mkdtemp, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { dirname, join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import ts from "typescript";
import { runGameDefinition } from "../analysis/game-build.js";
import { readDeviceClasses } from "../analysis/device-class.js";
import { partialGameSource } from "../analysis/runtime-game.js";
import type { GameModel } from "../analysis/game-model.js";

// docs/rules.md#arithmetic: where a computed number may go, what it lowers to, and what the build refuses.
// test/partial_js_tests.cpp runs the code it lowers to (test/fixtures/arithmetic).

const here = dirname(fileURLToPath(import.meta.url));
const authoring = join(here, "../../games/authoring.js");

/** A shop (0) and a buyer (1) around `body`, under a partial root. */
const game = (body: string) => `import { definePackage, deviceClass, event, transaction, number, ring, Sum, defineGame,
  plus, minus, times, div, mod, least, most, clamp } from ${JSON.stringify(authoring)};
export const game = defineGame({ state: { global: { total: Sum() } } });
export const shop = deviceClass({ name: "shop", state: { local: {
  stock: number({ min: 0, max: 20 }, 20), till: number({ min: 0, max: 100 }, 0), log: ring(4, { min: 0, max: 9 }) } } });
export const buyer = deviceClass({ name: "buyer", state: { local: {
  gold: number({ min: 0, max: 100 }, 50), bag: number({ min: 0, max: 8 }, 0) } } });
const { stock, till, log } = shop.state.local;
${body}
export default definePackage({ classes: [shop, buyer], root: "partial" });
`;

async function read(body: string): Promise<{ games?: GameModel[]; errors: string[] }> {
  const dir = await mkdtemp(join(tmpdir(), "tet-arithmetic-"));
  try {
    const file = join(dir, "game.ts");
    await writeFile(file, game(body));
    const program = ts.createProgram([file], { strict: true, noEmit: true, target: ts.ScriptTarget.ES2022,
      module: ts.ModuleKind.NodeNext, skipLibCheck: true });
    const types = ts.getPreEmitDiagnostics(program).map(item => ts.flattenDiagnosticMessageText(item.messageText, "\n"));
    if (types.length) return { errors: types };
    const diagnostics: ts.Diagnostic[] = [];
    try {
      const games = readDeviceClasses(await runGameDefinition(program, [authoring.replace(/\.js$/, ".d.ts")]), diagnostics);
      return { games, errors: diagnostics.filter(item => item.category === ts.DiagnosticCategory.Error)
        .map(item => ts.flattenDiagnosticMessageText(item.messageText, "\n")) };
    } catch (error) {
      return { errors: [(error as Error).message] };
    }
  } finally { await rm(dir, { recursive: true, force: true }); }
}

const source = (games: GameModel[], name: string) =>
  partialGameSource(games.find(item => item.classInfo?.name === name)!, []).split("\n").map(line => line.trim());

test("a computed number goes into a number's writes and tests; a field's limits are numbers", async () => {
  const { games, errors } = await read(`shop.on("restock", stock.set(plus(stock, 5)));
shop.on("half", till.subtract(div(till, 2))).precondition(stock.atLeast(minus(till, 3)));
shop.on("room", [till.addClamped(minus(stock.max, stock)), stock.subtractClamped(clamp(times(till, mod(till, 3)), least(1, 2), most(3, 4)))]);`);
  assert.deepEqual(errors, []);
  const shop = source(games!, "shop");
  // Writes of a computed number go through __w, which leaves it to the field's own write; stock.max is 20.
  assert.ok(shop.includes("__w(0, 0, __s(n.read(0) + 5));"), shop.join("\n"));
  assert.ok(shop.includes("__w(2, 1, __div(n.read(1), 2));"));
  assert.ok(shop.includes("__w(3, 1, __s(20 - n.read(0)));"));
  assert.ok(shop.includes("__w(4, 0, Math.max(Math.min(1, 2), Math.min(__s(n.read(1) * __mod(n.read(1), 3)), Math.max(3, 4))));"));
  assert.ok(shop.includes("if (phase === 0) return n.read(0) >= __s(n.read(1) - 3);"));
  assert.ok(shop.some(line => line.startsWith("function __w(k, f, v)")));
  // A class that computes nothing carries none of it.
  assert.ok(!source(games!, "buyer").some(line => line.includes("__s")));
});

test("a computed message entry stops at its declared min and max", async () => {
  const { games, errors } = await read(`const buy = transaction({ onPart: "assumeFailed",
  offer: { room: event.u32(0, 8, minus(buyer.state.local.bag.max, buyer.state.local.bag)) },
  answer: { n: event.u32(1, 5, least(stock, 9)) } });
buyer.on("buy", buy.request(buyer.state.local.bag.add(buy.answer.n)).response(stock.subtract(buy.offer.room))).precondition(shop.near);`);
  assert.deepEqual(errors, []);
  const buyer = source(games!, "buyer");
  assert.ok(buyer.some(line => line.includes("[Math.max(0, Math.min(__s(8 - n.read(0)), 8))]")), buyer.join("\n"));
  assert.ok(source(games!, "shop").some(line => line.includes("n.reply(1, [Math.max(1, Math.min(Math.min(n.read(0), 9), 5))]);")));
});

test("the build refuses a computed number where a write or a test takes none", async () => {
  const refused = async (body: string, message: RegExp) => {
    const { errors } = await read(body);
    assert.match(errors.join("\n"), message);
  };
  await refused(`shop.on("log", log.append(plus(stock, 1)));`, /A computed number goes into a number field's set, add/);
  await refused(`shop.on("share", game.state.global.total.add(plus(stock, 1)));`, /A computed number goes into a number field's/);
  await refused(`shop.on("sum", stock.set((plus as (...args: unknown[]) => ReturnType<typeof plus>)(stock)));`, /plus takes 2 numbers/);
});
