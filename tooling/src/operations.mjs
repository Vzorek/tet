import { Worker } from "node:worker_threads";
export function runProject(
  project,
  { simulate = false, scenario, timeout = 120000 } = {},
) {
  return new Promise((resolve, reject) => {
    const worker = new Worker(new URL("./job.mjs", import.meta.url), {
      workerData: { project, simulate, scenario },
      stdout: true,
      stderr: true,
    });
    // Compiler logs must never contaminate the MCP stdio protocol.
    worker.stdout.pipe(process.stderr);
    worker.stderr.pipe(process.stderr);
    const timer = setTimeout(
      () => finish(Error("TET operation exceeded its deadline")),
      timeout,
    );
    let done = false;
    function finish(error, result) {
      if (done) return;
      done = true;
      clearTimeout(timer);
      void worker.terminate();
      error ? reject(error) : resolve(result);
    }
    worker.on("message", (m) =>
      finish(m.error ? Error(m.error) : undefined, m.result),
    );
    worker.on("error", (e) => finish(e));
    worker.on("exit", (code) => {
      if (!done) finish(Error("TET worker exited before returning: " + code));
    });
  });
}
