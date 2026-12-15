import { checkExpectations, expectedFaults } from "./expectations.mjs";
import { compile, simulate, typescriptLibraries } from "./engine.mjs";
/** What a file of the project holds, read as JSON; a mistake in it names the file. */
function parsed(project, name, value) {
  try {
    return value ?? JSON.parse(project.files[name]);
  } catch (e) {
    throw Error(`${name}: ${e.message ?? e}`);
  }
}
async function run({ project, simulate: simulated, scenario, trace, names, explore: exploring }) {
  const built = await compile(project);
  const result = {
    ok: !!built.packageBytes,
    diagnostics: built.diagnostics,
    packageBytes: built.packageBytes,
    setups: built.setups,
    // What takes the package's bytes, against the 64 KiB a device caches (docs/compiler.md#package-size).
    ...(built.sizes && { sizes: built.sizes }),
    // What an agent session's simulation needs besides: the names table, and the metadata it works out the scenario's values from.
    ...(names && { names: built.names ?? "", metadata: built.metadata }),
  };
  if (!result.ok || !(simulated || exploring)) return result;
  // Many seeds of random play instead of the scenario's actions (docs/tet.md#tet-test-folder---explore).
  if (exploring) {
    try {
      if (!project.files["scenario.json"]) throw Error("scenario.json is needed");
      const { explore } = await import("./explore.mjs");
      const { default: factory } = await import("../dist/web/wasm/tet_simulator.js");
      const module = await factory({ print: () => {}, printErr: (s) => process.stderr.write(s + "\n") });
      const name = JSON.parse(project.files["game.build.json"] ?? "{}").name;
      return Object.assign(result, await explore(module, { ...built, name }, project.files,
        { ...exploring, libraries: await typescriptLibraries() }));
    } catch (e) {
      return { ...result, ok: false, error: String(e.message ?? e) };
    }
  }
  // A scenario or expectations that cannot be played or checked is a result too: it says why (docs/tet.md#tet-test-folder).
  try {
    // The mistakes that Studio's ▶ lists, at their lines; those of a scenario given in its place have none.
    const text = scenario === undefined || scenario === null ? project.files["scenario.json"] : undefined;
    if (text !== undefined) {
      const { keysOfRows, scenarioMistakes, valuesOf } = await import("../dist/shared.mjs");
      const rows = keysOfRows(built.metadata);
      const known = new Map([...valuesOf(built.names ?? "")].map(([name, own]) => [name, [...new Set([...own, ...(rows.get(name) ?? [])])]]));
      const mistakes = scenarioMistakes(text, known);
      if (mistakes.length)
        // One at the file's very start is about the whole file.
        return { ...result, ok: false, error: mistakes.map(({ file, line, column, message }) =>
          `${file}${line === 1 && column === 1 ? "" : `:${line}:${column}`}: ${message}`).join("\n") };
    }
    const value = parsed(project, "scenario.json", scenario);
    let played;
    try {
      played = await simulate(built.packageBytes, value, { trace, game: built.metadata });
    } catch (e) {
      throw Error(`scenario.json: ${e.message ?? e}`);
    }
    Object.assign(result, played);
    if (played.error) return { ...result, ok: false };
    if (project.files["expectations.json"]) {
      const expected = parsed(project, "expectations.json");
      let failures;
      try {
        failures = checkExpectations(result.frame, result.actions, expected);
      } catch (e) {
        throw Error(`expectations.json: ${e.message ?? e}`);
      }
      // An error or a problem that an assertion is about is what the test expects (docs/tet.md#expectationsjson).
      result.failures = expectedFaults(result.failures, expected);
      result.failures.push(...failures);
    }
    result.ok = result.failures.length === 0;
  } catch (e) {
    result.ok = false;
    result.error = String(e.message ?? e);
  }
  return result;
}
process.once("message", async (job) => {
  try {
    process.send({ result: await run(job) });
  } catch (e) {
    process.send({ error: String(e.message ?? e) });
  }
});
