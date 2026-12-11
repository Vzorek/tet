import assert from "node:assert/strict";
import { mkdir, mkdtemp, readFile, readdir, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { basename, join } from "node:path";
import { test } from "node:test";
import { fileURLToPath, pathToFileURL } from "node:url";
import { compileProject, type CompileOptions, type CompileResult } from "../analysis/codegen.js";
import { formatDiagnostic } from "../analysis/project.js";

const semantics = JSON.stringify(fileURLToPath(new URL("../semantics.js", import.meta.url)));
const runtime = JSON.stringify(fileURLToPath(new URL("../replication/index.js", import.meta.url)));
const prelude = `
import { BayouReplica as Replica, watermarkPolicy } from ${runtime};
import { arbitraryPredicate, defineOperation, ledgerEffect, submitStable } from ${semantics};
const config = { epoch: "test", authority: "a", members: ["a", "b"], stableTargets: { visits: "counter" } } as const;
const application = { initial: 0, apply: (state: number, payload: { count: number }) => state + payload.count };
`;

function operation(name: string, value: number, fields = ""): string {
  return `const ${name} = defineOperation({
    name: "${name}", effect: ledgerEffect("${name}Effect", {
      target: "visits", join: { kind: "counter", value: ${value} }, authorization: { kind: "unconditional" },
    }), ${fields}
  });`;
}

const trueInvariant = `
  verification: {
    model: {
      fields: { count: "int" }, invariant: { kind: "bool", value: true },
      transitions: { visit: { assignments: {} } },
    },
    property: "invariant-preservation", operation: "visit",
  },`;

const falseInvariant = `
  verification: {
    model: {
      fields: { count: "int" },
      invariant: { kind: "ge", left: { kind: "field", name: "count" }, right: { kind: "int", value: 0 } },
      transitions: { visit: { assignments: { count: { kind: "int", value: -1 } } } },
    },
    property: "invariant-preservation", operation: "visit",
  },`;

type Generated = { result: CompileResult; source?: string; file?: string; outDir: string };

async function project(
  run: (build: (source: string, options?: CompileOptions) => Promise<Generated>) => Promise<void>,
): Promise<void> {
  const directory = await mkdtemp(join(tmpdir(), "tet-codegen-"));
  const config = join(directory, "tsconfig.json");
  try {
    await writeFile(join(directory, "package.json"), '{"type":"module"}');
    await writeFile(config, JSON.stringify({
      compilerOptions: { strict: true, noEmit: true, target: "ES2022", module: "NodeNext", skipLibCheck: true },
      include: ["game.ts"],
    }));
    let serial = 0;
    await run(async (source, options) => {
      await writeFile(join(directory, "game.ts"), prelude + source);
      const outDir = join(directory, `output-${++serial}`);
      await mkdir(outDir);
      const result = await compileProject(config, outDir, options);
      const file = result.files.find(path => basename(path) === "game.js");
      return { result, outDir, file, source: file ? await readFile(file, "utf8") : undefined };
    });
  } finally {
    await rm(directory, { recursive: true, force: true });
  }
}

function diagnostics(result: CompileResult): string {
  return result.diagnostics.map(item => formatDiagnostic(item)).join("");
}

test("embeds the same catalog in real replica constructors and leaves lookalikes alone", async () => {
  await project(async build => {
    const source = `
      ${operation("visit", 1, trueInvariant)}
      const Actual = Replica;
      const a = new Actual(config, "a", application);
      const b = new Replica(config, "b", application, watermarkPolicy);
      class BayouReplica { constructor(_config: object, _id: string, _application: object) {} }
      const unrelated = new BayouReplica(config, "other", application);
    `;
    const optimized = await build(source);
    assert.ok(optimized.result.catalog, diagnostics(optimized.result));
    const { id } = optimized.result.catalog;
    assert.ok(optimized.source);
    assert.match(optimized.source, /new Actual\(config, "a", application, void 0, \{/);
    assert.match(optimized.source, /new Replica\(config, "b", application, watermarkPolicy, \{/);
    assert.match(optimized.source, /new BayouReplica\(config, "other", application\)/);
    assert.equal(optimized.source.split(id).length - 1, 2);

    const baseline = await build(source, { optimize: false });
    assert.equal(baseline.result.catalog, undefined);
    assert.match(baseline.source ?? "", /new Actual\(config, "a", application\)/);
  });
});

test("changes catalog identity when an accepted descriptor changes", async () => {
  await project(async build => {
    const constructor = 'const a = new Replica(config, "a", application);';
    const first = await build(operation("visit", 1) + constructor);
    const same = await build(operation("renamed", 1) + constructor);
    const changed = await build(operation("visit", 2) + constructor);
    assert.ok(first.result.catalog, diagnostics(first.result));
    assert.ok(changed.result.catalog, diagnostics(changed.result));
    assert.equal(same.result.catalog?.id, first.result.catalog.id);
    assert.notEqual(changed.result.catalog.id, first.result.catalog.id);
  });
});

test("emits baseline for unknown proof, and omits disproven or ambiguous descriptors", async () => {
  await project(async build => {
    const constructor = 'const a = new Replica(config, "a", application);';
    const unknown = await build(operation("visit", 1, trueInvariant) + constructor, { resourceLimit: 0 });
    assert.match(diagnostics(unknown.result), /warning GAME1003/);
    assert.equal(unknown.result.catalog, undefined);
    assert.match(unknown.source ?? "", /new Replica\(config, "a", application\)/);

    const mixed = await build(
      operation("good", 1) + operation("bad", 1, falseInvariant) + operation("otherGood", 2) + constructor,
    );
    assert.match(diagnostics(mixed.result), /warning GAME1002/);
    assert.deepEqual(mixed.result.catalog?.contributions.map(item => item.join), [{ kind: "counter", value: 2 }]);
  });
});

test("does not write new output when required semantic proof fails", async () => {
  await project(async build => {
    const checked = await build(operation("visit", 1, `requiresStable: true, ${trueInvariant}`) +
      'new Replica(config, "a", application);', { resourceLimit: 0 });
    assert.match(diagnostics(checked.result), /error GAME1003/);
    assert.deepEqual(checked.result.files, []);
    assert.deepEqual(await readdir(checked.outDir), []);
  });
});

test("does not mix automatic and explicit catalog configuration within a build", async () => {
  await project(async build => {
    const checked = await build(operation("visit", 1) + `
      new Replica(config, "a", application);
      new Replica(config, "b", application, watermarkPolicy, undefined);
    `);
    assert.equal(checked.result.catalog, undefined);
    assert.match(checked.source ?? "", /new Replica\(config, "a", application\)/);
    assert.match(checked.source ?? "", /new Replica\(config, "b", application, watermarkPolicy, undefined\)/);
  });
});

test("emitted code exchanges smaller packets and preserves replayed and permanent state", async () => {
  await project(async build => {
    const source = `
      ${operation("visit", 1, trueInvariant)}
      const left = new Replica(config, "a", application);
      const right = new Replica(config, "b", application);
      ${Array.from({ length: 10 }, (_, index) => `submitStable(left, visit, { count: 1 }, ${index});`).join("\n")}
      export const packet = left.snapshot();
      right.receive(packet, 10);
      export const view = right.view();
      export const stable = right.stable().counter("visits").toString();
      export const expanded = right.snapshotExpanded();
    `;
    const checked = await build(source);
    const baseline = await build(source, { optimize: false });
    assert.ok(checked.file, diagnostics(checked.result));
    assert.ok(baseline.file, diagnostics(baseline.result));
    const compact = await import(pathToFileURL(checked.file).href);
    const plain = await import(pathToFileURL(baseline.file).href);
    assert.equal(compact.view, 10);
    assert.equal(compact.stable, "10");
    assert.equal(compact.view, plain.view);
    assert.equal(compact.stable, plain.stable);
    assert.deepEqual(compact.expanded, plain.expanded);
    assert.equal(compact.packet.compilation, checked.result.catalog?.id);
    assert.ok(JSON.stringify(compact.packet).length < JSON.stringify(plain.packet).length);
  });
});

test("keeps a build unoptimized when a replica constructor alias or subclass cannot be rewritten safely", async () => {
  await project(async build => {
    const source = operation("visit", 1) + 'new Replica(config, "a", application);';
    for (const opaque of [
      'let Indirect = Replica; new Indirect(config, "b", application);',
      'class DifferentReplica extends Replica<number, { count: number }> {} new DifferentReplica(config, "b", application);',
    ]) {
      const checked = await build(source + opaque);
      assert.ok(checked.source, diagnostics(checked.result));
      assert.equal(checked.result.catalog, undefined);
      assert.match(checked.source, /new Replica\(config, "a", application\)/);
    }
  });
});
