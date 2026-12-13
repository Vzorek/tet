import { fork } from "node:child_process";
import { realpathSync } from "node:fs";
import { createRequire } from "node:module";
import { dirname } from "node:path";
import { fileURLToPath } from "node:url";
const require = createRequire(import.meta.url);
const own = (name) => fileURLToPath(new URL(name, import.meta.url));
// What the build may read: this package, and the folders npm put its modules in.
const readable = new Set([
  realpathSync(own("..")),
  ...["typescript", "esbuild-wasm", "z3-solver"].map((name) =>
    dirname(dirname(realpathSync(require.resolve(name + "/package.json")))),
  ),
]);
/** Builds a project, and simulates it, in a process of its own: a game's code runs there (docs/tet.md#what-a-games-code-can-do). */
export function runProject(
  project,
  { simulate = false, scenario, trace, timeout = 120000 } = {},
) {
  return new Promise((resolve, reject) => {
    const child = fork(own("job.mjs"), {
      cwd: own(".."),
      env: { SystemRoot: process.env.SystemRoot },
      execArgv: [
        "--permission",
        "--allow-worker",
        "--disable-warning=SecurityWarning",
        "--disable-warning=ExperimentalWarning",
        ...[...readable].map((path) => "--allow-fs-read=" + path),
        "--require=" + own("confine.cjs"),
      ],
      serialization: "advanced",
      stdio: ["ignore", "pipe", "pipe", "ipc"],
    });
    // Compiler logs must never contaminate the MCP stdio protocol.
    child.stdout.pipe(process.stderr, { end: false });
    child.stderr.pipe(process.stderr, { end: false });
    const timer = setTimeout(
      () => finish(Error("TET operation exceeded its deadline")),
      timeout,
    );
    let done = false;
    function finish(error, result) {
      if (done) return;
      done = true;
      clearTimeout(timer);
      child.kill("SIGKILL");
      error ? reject(error) : resolve(result);
    }
    child.on("message", (m) =>
      finish(m?.result ? undefined : Error(m?.error), m?.result),
    );
    child.on("error", (e) => finish(e));
    child.on("exit", (code) =>
      finish(Error("TET build exited before returning: " + code)),
    );
    child.send({ project, simulate, scenario, trace }, (e) => e && finish(e));
  });
}
