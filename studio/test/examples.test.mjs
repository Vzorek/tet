import { test, after } from "node:test";
import assert from "node:assert/strict";
import { fileURLToPath } from "node:url";
import { studioBuild, studioModules, tetBuild } from "./game-builds.mjs";

const modules = await studioModules();
after(() => modules.close());
const { examples, snakeProject } = await modules.load("/src/examples.ts");
const { validateProject } = await modules.load("/src/project.ts");

test("Studio's examples are the bundled games and the starter, each a valid project with its game's name", () => {
  assert.deepEqual(
    examples.map((e) => e.name),
    ["GhostBuster", "Routing game", "Flag race", "Chords", "Card trucks", "Snake", "Discovery trail"],
  );
  for (const example of examples) {
    const project = validateProject(example.project());
    assert.equal(project.name, example.name);
    assert.ok(!Object.values(project.files).some((text) => text.includes("../authoring.js")), example.name);
    assert.match(JSON.parse(project.files["game.build.json"]).name, /^[-a-z0-9_]+$/, example.name);
  }
});

test("the Snake example is ts/games/snake, with its setup", () => {
  const files = snakeProject().files;
  assert.deepEqual(Object.keys(files).sort(), [
    "expectations.json",
    "game-generic.ts",
    "game-logic.ts",
    "game.build.json",
    "game.ts",
    "picture.ts",
    "scenario.json",
    "setup.ts",
    "snake.ts",
    "tsconfig.json",
  ]);
  assert.ok(!Object.values(files).some((text) => text.includes("../authoring.js")));
});

test("the Snake example builds in Studio to the package and setup of tet build ts/games/snake", async () => {
  const studio = await studioBuild(modules, snakeProject());
  const errors = (result) => result.diagnostics.filter((d) => d.category === "error");
  assert.deepEqual(errors(studio), []);
  const cli = await tetBuild(
    modules,
    fileURLToPath(new URL("../../ts/games/snake/", import.meta.url)),
  );
  assert.deepEqual(errors(cli), []);
  assert.ok(studio.packageBytes?.length);
  assert.deepEqual(Buffer.from(studio.packageBytes), Buffer.from(cli.packageBytes));
  const setups = (result) => result.setups.map(({ file: _, ...setup }) => setup);
  assert.deepEqual(setups(studio), setups(cli));
  assert.deepEqual(setups(studio), [
    { number: 1, name: "Snake", game: "snake", values: "", devices: "", cards: "" },
  ]);
});

test("the routing game's scenario fits its build: the routers' values are worked out, and a row's keys may still be given", async () => {
  const { valuesOf } = await modules.load("/simulator/game.js");
  const { keysOfRows, scenarioMistakes } = await modules.load("/src/scenario.ts");
  const { scenarioValues } = await modules.load(fileURLToPath(new URL("../../ts/analysis/scenario-values.ts", import.meta.url)));
  const project = examples.find((e) => e.id === "routing-game").project();
  const built = await studioBuild(modules, project);
  assert.deepEqual(built.diagnostics.filter((d) => d.category === "error"), []);
  const fields = valuesOf(built.names), keys = keysOfRows(built.metadata);
  assert.ok(keys.get("source").includes("router") && keys.get("source").includes("links"), JSON.stringify([...keys]));
  // The scenario gives the routers and the network; ▶ works out each router's place and links, as `tet test` does.
  assert.deepEqual(scenarioMistakes(project.files["scenario.json"], fields), []);
  const played = scenarioValues(built.metadata, JSON.parse(project.files["scenario.json"]));
  assert.deepEqual(played.devices.filter((d) => d.identifier).map((d) => [d.identifier, d.values.router, d.values.links]),
    [["A", 0, 2], ["B", 1, 5], ["C", 2, 2]]);
  assert.equal(played.values.network, undefined);
  // A router's value given by hand is a key of its class's row: the fields alone miss it, the row's keys take it.
  const scenario = JSON.parse(project.files["scenario.json"]);
  scenario.devices[1].values.router = 0;
  const text = JSON.stringify(scenario);
  assert.ok(scenarioMistakes(text, fields).some((m) => /no value "router"/.test(m.message)));
  const allowed = new Map([...fields].map(([name, own]) => [name, [...own, ...(keys.get(name) ?? [])]]));
  assert.deepEqual(scenarioMistakes(text, allowed), []);
  assert.throws(() => scenarioValues(built.metadata, { ...scenario, devices: scenario.devices.map((d) =>
    d.identifier === "B" ? { ...d, values: { ...d.values, router: 0 } } : d) }), /B's router is 1/);
});
