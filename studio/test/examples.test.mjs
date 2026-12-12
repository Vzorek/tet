import { test, after } from "node:test";
import assert from "node:assert/strict";
import { fileURLToPath } from "node:url";
import { studioBuild, studioModules, tetBuild } from "./game-builds.mjs";

const modules = await studioModules();
after(() => modules.close());
const { examples, snakeProject } = await modules.load("/src/examples.ts");
const { validateProject } = await modules.load("/src/project.ts");

test("Studio's examples are GhostBuster, Snake and Discovery trail, each a valid project", () => {
  assert.deepEqual(
    examples.map((e) => e.name),
    ["GhostBuster", "Snake", "Discovery trail"],
  );
  for (const example of examples) {
    const project = validateProject(example.project());
    assert.equal(project.name, example.name);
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
