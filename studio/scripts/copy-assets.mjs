import { mkdir, copyFile, rm, readFile, writeFile } from "node:fs/promises";
import { fileURLToPath } from "node:url";
import { spawnSync } from "node:child_process";
import { build } from "vite";
const root = new URL("../", import.meta.url);
// Studio's sources import Schwi's from bricks.
const bricks = spawnSync("python3", [fileURLToPath(new URL("../scripts/bricks.py", root)), "checkout"], { stdio: "inherit" });
if (bricks.error) throw bricks.error;
if (bricks.status !== 0) process.exit(bricks.status ?? 1);
await mkdir(new URL("public/compiler/", root), { recursive: true });
for (const [source, target] of [
  ["esbuild-wasm/esbuild.wasm", "esbuild.wasm"],
  ["z3-solver/build/z3-built.js", "z3-built.js"],
  ["z3-solver/build/z3-built.wasm", "z3-built.wasm"],
])
  await copyFile(
    new URL(
      (source.startsWith("z3-solver/")
        ? "../ts/node_modules/"
        : "node_modules/") + source,
      root,
    ),
    new URL("public/compiler/" + target, root),
  );
// The simulated game is the admin's own page (docs/tutorial.md), so that it changes with it.
const page = new URL("public/simulator/", root), admin = new URL("../admin/web/", root);
await rm(page, { recursive: true, force: true });
await mkdir(page, { recursive: true });
for (const name of ["app.js", "live.js", "setups.js", "style.css"])
  await copyFile(new URL(name, admin), new URL(name, page));
for (const name of ["agent.js", "buttons.js", "isolated.js", "simulator.js", "simulator.css"])
  await copyFile(new URL("simulator/" + name, root), new URL(name, page));
// What runs a project's code is one script each, as it runs where it can load nothing (simulator/isolated.js).
for (const [entry, outDir, name] of [
  ["simulator/worker.js", "public/simulator/", "worker.js"],
  ["src/simulation.worker.ts", "public/simulator/", "trace.js"],
  ["src/compiler.worker.ts", "public/compiler/", "compiler.js"],
])
  await build({
    configFile: false, root: fileURLToPath(root), publicDir: false, logLevel: "warn",
    build: {
      target: "es2022", outDir, emptyOutDir: false, copyPublicDir: false, chunkSizeWarningLimit: 1e5,
      lib: { entry, formats: ["iife"], name: "isolated", fileName: () => name },
    },
  });
let html = await readFile(new URL("index.html", admin), "utf8");
for (const [from, to] of [
  ['<script type="module" src="./app.js"></script>', '<script type="module" src="./simulator.js"></script>'],
  ['<link rel="stylesheet" href="./style.css">', '<link rel="stylesheet" href="./style.css"><link rel="stylesheet" href="./simulator.css">'],
]) {
  if (!html.includes(from))
    throw new Error("The admin's page no longer has " + from);
  html = html.replace(from, to);
}
await writeFile(new URL("index.html", page), html);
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
