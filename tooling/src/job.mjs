import { checkExpectations } from "./expectations.mjs";
import { compile, simulate } from "./engine.mjs";
async function run({ project, simulate: simulated, scenario }) {
  const built = await compile(project);
  const result = {
    ok: !!built.packageBytes,
    diagnostics: built.diagnostics,
    packageBytes: built.packageBytes,
    setups: built.setups,
  };
  if (!result.ok || !simulated) return result;
  Object.assign(
    result,
    await simulate(
      built.packageBytes,
      scenario ?? JSON.parse(project.files["scenario.json"]),
    ),
  );
  if (project.files["expectations.json"]) {
    result.failures.push(
      ...checkExpectations(
        result.frame,
        result.actions,
        JSON.parse(project.files["expectations.json"]),
      ),
    );
    result.ok = result.failures.length === 0;
  }
  return result;
}
process.once("message", async (job) => {
  try {
    process.send({ result: await run(job) });
  } catch (e) {
    process.send({ error: String(e.message ?? e) });
  }
});
