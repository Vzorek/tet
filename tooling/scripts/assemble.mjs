// Build-time repository adapters. The resulting package never traverses outside itself.
import { build } from "esbuild";
import { cp, mkdir, writeFile, readFile, rm, access } from "node:fs/promises";
import { fileURLToPath } from "node:url";
const root = new URL("../", import.meta.url);
await mkdir(new URL("dist", root), { recursive: true });
await build({
  entryPoints: [fileURLToPath(new URL("src/shared.ts", root))],
  outfile: fileURLToPath(new URL("dist/shared.mjs", root)),
  bundle: true,
  platform: "node",
  format: "esm",
  packages: "external",
});
await rm(new URL("dist/web", root), { recursive: true, force: true });
await cp(new URL("../../studio/dist", root), new URL("dist/web", root), {
  recursive: true,
});
await cp(
  new URL("../ts/games/authoring.d.ts", root),
  new URL("dist/authoring.d.ts", root),
);
await cp(
  new URL("../ts/verification/model.ts", root),
  new URL("dist/model.ts", root),
);
await writeFile(new URL("dist/package.json", root), '{"type":"module"}\n');
for (const name of [
  "wasm/tet_simulator.js",
  "wasm/tet_simulator.wasm",
  "deployment-core/root.js",
  "deployment-core/root.wasm",
]) {
  await access(new URL("dist/web/" + name, root));
}
// Refuse a missing or unbuilt Studio entry point.
const html = await readFile(new URL("dist/web/index.html", root), "utf8");
if (!html.includes("assets/"))
  throw Error("Build Studio before assembling TET tooling");

await cp(new URL("../docs/local-tooling.md", root), new URL("dist/local-tooling.md", root));
