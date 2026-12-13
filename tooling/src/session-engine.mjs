// The simulated game of an agent session (docs/tet.md#agents-in-the-app), in a process of its own, as a game's code runs there
// (docs/tet.md#what-a-games-code-can-do): Studio's own simulated game (studio/simulator/game.js) and the methods its worker answers,
// asked by the session (tooling/src/session.mjs) over IPC, one at a time.
import { readFile, readdir } from "node:fs/promises";
import { createRequire } from "node:module";
import { dirname, join } from "node:path";
import {
  SimulatedGame,
  buttonsOf,
  valuesOf,
  simulatedMethods,
  compilePlayers,
  scenarioMistakes,
  normalizeDiagnostic,
} from "../dist/shared.mjs";
const require = createRequire(import.meta.url);

let game = null, module = null, libraries = null;

/// TypeScript's libraries, which players.ts is checked against, as Studio's compiler has them.
async function typescriptLibraries() {
  const lib = dirname(require.resolve("typescript/lib/lib.es2022.d.ts"));
  return Object.fromEntries(
    await Promise.all(
      (await readdir(lib))
        .filter((name) => /^lib\..*\.d\.ts$/.test(name))
        .map(async (name) => ["/lib/" + name, await readFile(join(lib, name), "utf8")]),
    ),
  );
}

const methods = {
  /// Plays a built game on the scenario's devices, with the simulated players of players.ts, as the simulator's page does once Studio
  /// gives it a game (studio/src/main.ts): `{ view }`, or `{ problems }` if the scenario or players.ts cannot be played.
  async load({ name, hex, names, files, scenario, kept = null }) {
    const values = valuesOf(names), buttons = buttonsOf(files), source = files["players.ts"];
    libraries ??= await typescriptLibraries();
    const players = source
      ? compilePlayers(source, libraries, {
          values: [...new Set([...values.values()].flat())],
          buttons: [...new Set(Object.values(buttons).flatMap((types) => Object.values(types).flatMap((b) => [...b.held, ...b.pressed])))],
        })
      : { diagnostics: [], code: "", lines: [] };
    const problems = [...scenarioMistakes(JSON.stringify(scenario), values), ...players.diagnostics.map(normalizeDiagnostic)];
    if (problems.some((item) => item.severity === "error")) return { problems };
    if (!module) {
      const { default: factory } = await import("../dist/web/wasm/tet_simulator.js");
      module = await factory({ print: () => {}, printErr: (s) => process.stderr.write(s + "\n") });
    }
    const code = players.code
      ? (await import("data:text/javascript," + encodeURIComponent(players.code + "\n//# sourceURL=players.js"))).default
      : {};
    game?.dispose();
    game = null;
    const next = new SimulatedGame(module, { name, hex, names, buttons, scenario, players: code, lines: players.lines, kept });
    next.prepare();
    next.start();
    game = next;
    return { view: game.view(), buttons };
  },
  ...simulatedMethods(() => {
    if (!game) throw Error("No simulation runs: run one first (simulator_run)");
    return game;
  }),
};

process.on("message", async ({ id, method, args }) => {
  let reply;
  try {
    if (!Object.hasOwn(methods, method)) throw Error("The simulator cannot " + method);
    reply = { id, result: await methods[method](...args) };
  } catch (e) {
    reply = { id, error: String(e?.message ?? e) };
  }
  process.send(reply);
});
