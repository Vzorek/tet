import { spawnSync } from "node:child_process";
import { mkdir, copyFile } from "node:fs/promises";
import { fileURLToPath } from "node:url";
const root = fileURLToPath(new URL("../", import.meta.url));
const build = process.env.STUDIO_WASM_BUILD || root + "build-wasm";
for (const [command, args] of [
  [
    process.env.EMCMAKE || "emcmake",
    [
      "cmake",
      "-S",
      root + "../tet/simulator",
      "-B",
      build,
      "-DCMAKE_BUILD_TYPE=Release",
    ],
  ],
  ["cmake", ["--build", build, "-j", process.env.BUILD_JOBS || "4"]],
]) {
  const result = spawnSync(command, args, { stdio: "inherit" });
  if (result.error) throw result.error;
  if (result.status !== 0) process.exit(result.status ?? 1);
}
await mkdir(root + "public/wasm", { recursive: true });
for (const name of ["tet_simulator.js", "tet_simulator.wasm"])
  await copyFile(build + "/" + name, root + "public/wasm/" + name);
