import { readFile, readdir } from "node:fs/promises";
import { createRequire } from "node:module";
import { dirname, join } from "node:path";
import * as esbuild from "esbuild-wasm/esm/browser.js";
import {
  buildBrowserGame,
  probeAdapter,
  validateScenario,
  commandLine,
  scenarioValues,
} from "../dist/shared.mjs";
import { defaultBuildFile } from "./workspace.mjs";
const require = createRequire(import.meta.url);
// esbuild itself would be another process; as Wasm it is made for browsers.
globalThis.self ??= globalThis;
const bundler = readFile(require.resolve("esbuild-wasm/esbuild.wasm")).then(
  async (bytes) =>
    esbuild.initialize({
      wasmModule: await WebAssembly.compile(bytes),
      worker: false,
    }),
);
// The devices' engine, which `tet test` plays a game in: with it the build tries whether each class loads and renders on a
// device, as Studio's does (docs/errors.md#limits). One instance serves every build of the process.
let devices;
const engine = () =>
  (devices ??= import("../dist/web/wasm/tet_simulator.js").then(({ default: factory }) =>
    factory({ print: () => {}, printErr: (s) => process.stderr.write(s + "\n") }),
  ));
/** TypeScript's libraries, by their path in a build: what a game and players.ts are checked against. */
export async function typescriptLibraries() {
  const lib = dirname(require.resolve("typescript/lib/lib.es2022.d.ts"));
  return Object.fromEntries(
    await Promise.all(
      (await readdir(lib))
        .filter((n) => /^lib\..*\.d\.ts$/.test(n))
        .map(async (n) => ["/lib/" + n, await readFile(join(lib, n), "utf8")]),
    ),
  );
}
export async function compile(project) {
  await bundler;
  const loader = await engine();
  const libraries = await typescriptLibraries();
  const config = JSON.parse(
    project.files["game.build.json"] ?? defaultBuildFile,
  );
  if (
    typeof config.name !== "string" ||
    !/^[-a-zA-Z0-9_]{1,64}$/.test(config.name) ||
    !Number.isInteger(config.revision) ||
    config.revision < 1 ||
    config.revision > 0xffffffff
  )
    throw Error("Invalid game.build.json name or revision");
  return buildBrowserGame(
    {
      ...project.files,
      "/authoring.d.ts": await readFile(
        new URL("../dist/authoring.d.ts", import.meta.url),
        "utf8",
      ),
      "/verification/model.ts": await readFile(
        new URL("../dist/model.ts", import.meta.url),
        "utf8",
      ),
    },
    {
      libraries,
      name: config.name,
      revision: config.revision,
      platform: { build: esbuild.build, probe: probeAdapter },
      loadLogic: (classes, arenaBytes, deviceType) => loader.loadLogic(classes, arenaBytes, deviceType ?? ""),
    },
  );
}
/**
 * Plays `scenario.json` as `tet test` does (docs/tet.md#tet-test-folder). A device with `joinsAt` is off until that many seconds
 * after the game first starts, and one with `leavesAt` is switched off then, as in Studio (`step` in studio/simulator/game.js).
 * An action the engine refuses, such as an input to a device that is off, ends the play: the result says why, with what was played.
 * The engine's trace, all that happened with the radio messages, is kept in its memory for as long as the play runs, so it is
 * kept by default only for a scenario of at most `TRACE_LIMIT` ms (docs/tet.md#tet-test-folder); `trace` says otherwise. It
 * comes back as the engine's JSON text, which is written to disk as it is rather than parsed. With the build's metadata as
 * `game`, a device with an identifier gets the values `setup.fromIdentifier` and a graph's `neighbours` give
 * (`scenarioValues`, docs/tutorial.md#scenariojson).
 */
export const TRACE_LIMIT = 120000;
export async function simulate(bytes, value, { trace, game } = {}) {
  // The values a setup tool works out for a row, from the game's metadata, as a setup file's rows get them.
  const scenario = game ? scenarioValues(game, validateScenario(value)) : validateScenario(value);
  const traced = trace ?? scenario.duration <= TRACE_LIMIT;
  const { default: factory } =
    await import("../dist/web/wasm/tet_simulator.js");
  const module = await factory({
    print: () => {},
    printErr: (s) => process.stderr.write(s + "\n"),
  });
  const hex = Buffer.from(bytes).toString("hex");
  const engine = new module.TetSimulator(
    hex,
    JSON.stringify({
      ...scenario,
      trace: traced,
      devices: scenario.devices.map((device) => ({ ...device, on: !device.joinsAt })),
    }),
  );
  const actions = [],
    changes = [],
    shown = [];
  // Passes time until `end`, noting each second, or rarer in a long one, what has changed on the screens.
  const step = Math.max(1000, Math.ceil(scenario.duration / 1000));
  let now = 0;
  const advance = (end) => {
    while (now < end) {
      now = Math.min(end, now - (now % step) + step);
      engine.advanceTo(now);
      for (const d of JSON.parse(engine.readFrame()).devices) {
        if (shown[d.index] === d.shown) continue;
        shown[d.index] = d.shown;
        changes.push({ time: now, device: d.name, shown: d.shown });
      }
    }
  };
  // Who joins and leaves, in time, once the game has started: before an action at the same time.
  let powers = [];
  const power = (end) => {
    for (const p of powers.filter((p) => p.time <= end)) {
      advance(p.time);
      engine.power(p.device, p.on);
      changes.push({ time: p.time, device: scenario.devices[p.device].name, on: p.on });
    }
    powers = powers.filter((p) => p.time > end);
  };
  // Cards by name, as the engine lists them.
  const cards = new Map(
    JSON.parse(engine.readFrame()).cards.map((c) => [c.name, c.index]),
  );
  let error;
  try {
    let started = false;
    for (const [index, a] of [...(scenario.actions ?? [])]
      .sort((a, b) => a.time - b.time)
      .entries()) {
      power(a.time);
      advance(a.time);
      let accepted, visit, scheduled;
      try {
        if (a.type === "input") accepted = engine.dispatch(a.device, a.name);
        else if (a.type === "move") engine.move(a.device, a.x, a.y);
        else if (a.type === "present") {
          // A visit is accepted once it is on the card (docs/cards.md).
          visit = engine.present(cards.get(a.card), a.device, a.input ?? "");
          accepted = visit.outcome === "Committed";
        } else if (a.type === "withdraw") engine.withdraw(cards.get(a.card));
        else {
          // A scheduled start or pause says its number in the timeline, which a `cancel` names.
          const entry = engine.command(commandLine(a));
          if (a.in != null) scheduled = entry;
        }
      } catch (e) {
        error = `Action ${index} (${a.type} at ${a.time} ms): ${e.message ?? e}`;
        break;
      }
      actions.push({
        ...a,
        ...(accepted === undefined ? {} : { accepted }),
        ...(visit ? { outcome: visit.outcome, refused: visit.refused } : {}),
        ...(scheduled === undefined ? {} : { entry: scheduled }),
      });
      if (a.type === "command" && a.name === "start" && !started) {
        started = true;
        scenario.devices.forEach((device, i) => {
          for (const [key, on] of [["joinsAt", true], ["leavesAt", false]])
            if (device[key] > 0) powers.push({ time: a.time + (a.in ?? 0) * 1000 + device[key] * 1000, device: i, on });
        });
        powers.sort((a, b) => a.time - b.time);
      }
    }
    if (!error) {
      power(scenario.duration);
      advance(scenario.duration);
    }
    const frame = JSON.parse(engine.readFrame());
    const failures = frame.devices
      .filter((d) => d.error || d.problem)
      .map((d) => ({ device: d.index, error: d.error, problem: d.problem }));
    // A render's calls out of range: the board ignores them, and so does the test's outcome (docs/screens.md#what-a-device-can-do).
    const warnings = frame.devices.flatMap((d) =>
      (d.renderWarnings ?? []).map((warning) => ({ device: d.index, warning })),
    );
    return {
      ok: !error && failures.length === 0,
      ...(error ? { error } : {}),
      failures,
      ...(warnings.length ? { warnings } : {}),
      frame,
      actions,
      changes,
      ...(traced ? { trace: engine.exportTrace() } : { traced: false }),
    };
  } catch (e) {
    // Wasm's memory ends at 1 GiB (simulator/CMakeLists.txt); a trace is what fills it.
    if (traced && /bad_alloc/.test(e.message ?? e))
      throw Error(`${e.message ?? e}: the trace outgrew the engine's memory; play it without (--no-trace)`);
    throw e;
  } finally {
    engine.delete();
  }
}
