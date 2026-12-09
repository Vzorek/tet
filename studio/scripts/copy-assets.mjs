import { mkdir, copyFile } from "node:fs/promises";
import { fileURLToPath } from "node:url";
const root = new URL("../", import.meta.url);
await mkdir(new URL("public/compiler/", root), { recursive: true });
for (const [source, target] of [
  ["esbuild-wasm/esbuild.wasm", "esbuild.wasm"],
  ["z3-solver/build/z3-built.js", "z3-built.js"],
  ["z3-solver/build/z3-built.wasm", "z3-built.wasm"],
])
  await copyFile(
    new URL(
      (source.startsWith("z3-solver/")
        ? "../tet/ts/node_modules/"
        : "node_modules/") + source,
      root,
    ),
    new URL("public/compiler/" + target, root),
  );
console.log(
  "Compiler assets copied to " +
    fileURLToPath(new URL("public/compiler/", root)),
);
// A source-only checkout must compile the real runtime before producing a distributable.
const { access } = await import("node:fs/promises");
for (const name of ["tet_simulator.js", "tet_simulator.wasm"])
  try {
    await access(new URL("public/wasm/" + name, root));
  } catch {
    throw new Error("Missing simulator Wasm; run npm run build:wasm first.");
  }

for (const name of ["root.js", "root.wasm"]) {
  try { await access(new URL("public/deployment-core/" + name, root)); }
  catch { throw new Error("Missing deployment Wasm; run npm run build:deployment first."); }
}
