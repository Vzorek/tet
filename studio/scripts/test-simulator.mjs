// Tests what docs/tutorial.md tells of, on the built Studio: plays the example and the card games without a page, then
// the example in a browser, and bundles on simulated devices.
import { spawn, spawnSync } from "node:child_process";
import { mkdtemp, rm } from "node:fs/promises";
import { createServer } from "node:net";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { fileURLToPath } from "node:url";

const studio = fileURLToPath(new URL("../", import.meta.url)), tet = join(studio, "../");
const folder = await mkdtemp(join(tmpdir(), "tet-ghostbuster-"));
const port = await new Promise(done => {
  const server = createServer().listen(0, "127.0.0.1", () => {
    const { port } = server.address();
    server.close(() => done(port));
  });
});
const preview = spawn(process.execPath, ["node_modules/vite/bin/vite.js", "preview", "--host", "127.0.0.1", "--port", port, "--strictPort"],
  { cwd: studio, stdio: "ignore" });
const env = { ...process.env, STUDIO_URL: `http://127.0.0.1:${port}/` };

function run(...args) {
  if (spawnSync(process.execPath, args, { cwd: studio, env, stdio: "inherit" }).status !== 0)
    throw new Error(`${args[0]} failed`);
}

try {
  run(join(tet, "ts/dist/analysis/game-build-cli.js"), "--project", join(tet, "ts/games/ghostbuster/tsconfig.json"), "--out-dir", folder);
  run(join(tet, "simulator/example_tests.mjs"), "public/wasm/tet_simulator.js", folder);

  for (const game of ["card-trucks", "routing-game"])
    run(join(tet, "ts/dist/analysis/game-build-cli.js"), "--project", join(tet, `ts/games/${game}/tsconfig.json`),
      "--out-dir", join(folder, game));

  run(join(tet, "simulator/card_tests.mjs"), "public/wasm/tet_simulator.js", join(folder, "card-trucks"),
    join(folder, "routing-game"));

  for (let i = 0; i < 100 && !(await fetch(env.STUDIO_URL).catch(() => null)); ++i)
    await new Promise(done => setTimeout(done, 100));

  run("test/simulator-browser.mjs");
  run("test/isolation-browser.mjs");
  run("test/bundle-browser.mjs");
} finally {
  preview.kill();
  await rm(folder, { recursive: true });
}
