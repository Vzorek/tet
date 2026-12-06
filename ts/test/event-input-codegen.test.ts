import assert from "node:assert/strict";
import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath, pathToFileURL } from "node:url";
import { buildNativeGame } from "../analysis/native-game.js";
import { formatDiagnostic } from "../analysis/project.js";

const authoring = fileURLToPath(new URL("../../native/authoring.js", import.meta.url));

async function withProject(run: (build: (source: string, name: string) => ReturnType<typeof buildNativeGame>) => Promise<void>) {
  const temp = await mkdtemp(join(tmpdir(), "tet-input-registration-"));
  try {
    await writeFile(join(temp, "package.json"), '{"type":"module"}');
    const config = join(temp, "tsconfig.json");
    await writeFile(config, JSON.stringify({
      compilerOptions: { strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true },
      include: ["game.ts"],
    }));
    await run(async (source, name) => {
      await writeFile(join(temp, "game.ts"), `
        import { definePackage, DeviceClass, event, random, object, local } from ${JSON.stringify(authoring)};
        const player = new DeviceClass("player", { state: object({ health: local.number(100) }) });
        ${source}
        export default definePackage({ root: "full", remoteReconciliation: "always", classes: [player] });
      `);
      return buildNativeGame(config, join(temp, name));
    });
  } finally {
    await rm(temp, { recursive: true, force: true });
  }
}

test("class event payloads encode recorded values at their widths and deterministic random slots", async () => {
  await withProject(async build => {
    const result = await build(`
      const inputs = event.capture({
        roll: random.u32(1, 6),
        list: event.list(2, event.u32(0, 7)),
        damage: event.u32(1, 20),
      });
      const hit = player.state.health.subtractClamped(inputs.list.at(1));
      player.registerEvent("hit", inputs, player.state.health.atLeast(inputs.damage), hit, hit);
      const reset = player.state.health.set(100);
      player.registerEvent("reset", player.state.health.atLeast(0), reset, reset);
    `, "generated");
    assert.equal(result.files.length, 2, result.diagnostics.map(diagnostic => formatDiagnostic(diagnostic)).join(""));
    const [headerFile, javascriptFile] = result.files;
    const header = await readFile(headerFile, "utf8");
    assert.match(header, /event_payload_bytes = 4;/);
    assert.match(header, /using EventPayload = std::array<std::uint8_t, event_payload_bytes>;/);
    assert.match(header, /input_damage\{\.offset = 1u, \.width = 1u\};/);
    assert.match(header, /input_list\{\.offset = 2u, \.width = 1u\};/);
    assert.doesNotMatch(header, /input_roll/);
    assert.match(header, /\.code = 1u, \.min = 1u, \.max = 20u, \.count = 1u, \.recorded = true, \.offset = 0u/);
    assert.match(header, /\.code = 2u, \.min = 0u, \.max = 7u, \.count = 2u, \.recorded = true, \.offset = 1u/);
    assert.match(header, /\.code = 3u, \.min = 1u, \.max = 6u, \.count = 1u/);
    assert.match(header, /\.field = 0u, \.comparison = Compare::GreaterEqual, \.value = 0u, \.capture = 1u, \.element = 0u/);
    assert.equal(header.match(/game_application<operations, bounds, event_payload_bytes, layout>/g)?.length, 2);
    const javascript = await readFile(javascriptFile, "utf8");
    assert.doesNotMatch(javascript, /"damage"|"list"|"roll"|"hit"|"reset"/);
    const { default: data } = await import(pathToFileURL(javascriptFile).href);
    assert.equal(data.classes[0].eventPayloadBytes, 4);
    assert.deepEqual(data.classes[0].operations[0][5], [[1, 1, 20, 1, 1], [2, 0, 7, 2, 1], [3, 1, 6, 1]]);
    assert.deepEqual(data.classes[0].predicates[0], [1, 1, 0, 0, 1, 0]);
  });
});

test("an event's code byte and recorded values fit a device's payload bytes", async () => {
  await withProject(async build => {
    const source = (count: number) => `
      const inputs = event.capture({ values: event.list(${count}, event.u32(0, 4294967295)) });
      const set = player.state.health.set(inputs.values.at(0));
      player.registerEvent("set", inputs, player.state.health.atLeast(0), set, set);
    `;
    const atLimit = await build(source(23), "accepted");
    assert.equal(atLimit.files.length, 2, atLimit.diagnostics.map(diagnostic => formatDiagnostic(diagnostic)).join(""));
    assert.match(await readFile(atLimit.files[0], "utf8"), /event_payload_bytes = 93;/);
    const tooLarge = await build(source(24), "rejected");
    assert.deepEqual(tooLarge.files, []);
    assert.match(tooLarge.diagnostics.map(diagnostic => formatDiagnostic(diagnostic)).join(""), /set takes 97 B as a payload; a device accepts at most 96 B/);
  });
});
