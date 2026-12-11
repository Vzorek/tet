#!/usr/bin/env node
/**
 * Makes build/tet.tgz, the `tet` command for who makes games:
 *
 *     node scripts/package.mjs          needs Node.js 24, Python, CMake and Emscripten
 *     node scripts/package.mjs --again  without installing packages and building the WebAssembly again
 */
import { spawnSync } from "node:child_process";
import { mkdir, readFile, rename, stat } from "node:fs/promises";
import { join } from "node:path";
import { fileURLToPath } from "node:url";

const root = fileURLToPath(new URL("..", import.meta.url));
const again = process.argv.includes("--again");

/** Runs npm; a shell finds npm.cmd on Windows. */
function npm(folder, ...args) {
  console.log(`\n${folder}: npm ${args.join(" ")}`);
  const { status, error } = spawnSync("npm", args, {
    cwd: join(root, folder), stdio: "inherit", shell: process.platform === "win32",
  });

  if (error) throw error;
  if (status !== 0) process.exit(status ?? 1);
}

if (!again) {
  for (const folder of ["ts", "studio", "tooling"])
    npm(folder, "ci", "--no-audit", "--no-fund");

  npm("studio", "run", "build:wasm");
  npm("studio", "run", "build:deployment");
}

npm("studio", "run", "build");

const out = join(root, "build"), { version } = JSON.parse(await readFile(join(root, "tooling/package.json"), "utf8"));
await mkdir(out, { recursive: true });
npm("tooling", "pack", "--pack-destination", out);

// A release's file has the same name each time, so that its address stays.
const tgz = join(out, "tet.tgz");
await rename(join(out, `tet-tooling-${version}.tgz`), tgz);
console.log(`\n${tgz}, ${((await stat(tgz)).size / 1e6).toFixed(1)} MB, version ${version}`);
