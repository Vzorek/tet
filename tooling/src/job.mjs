import { parentPort, workerData } from "node:worker_threads";
import { checkExpectations } from "./expectations.mjs";
import { compile, simulate } from "./engine.mjs";
try {
  const built = await compile(workerData.project);
  const result = {
    ok: !!built.packageBytes,
    diagnostics: built.diagnostics,
    packageBytes: built.packageBytes,
  };
  if (result.ok && workerData.simulate)
    Object.assign(
      result,
      await simulate(
        built.packageBytes,
        workerData.scenario ??
          JSON.parse(workerData.project.files["scenario.json"]),
      ),
    );
  if (
    result.ok &&
    workerData.simulate &&
    workerData.project.files["expectations.json"]
  ) {
    result.failures.push(
      ...checkExpectations(
        result.frame,
        result.actions,
        JSON.parse(workerData.project.files["expectations.json"]),
      ),
    );
    result.ok = result.failures.length === 0;
  }
  parentPort.postMessage({ result });
} catch (e) {
  parentPort.postMessage({ error: String(e.message ?? e) });
}
