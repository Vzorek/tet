import { checkExpectations, expectedFaults } from "./expectations.mjs";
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
    const expected = JSON.parse(project.files["expectations.json"]);
    const failures = checkExpectations(result.frame, result.actions, expected);
    // An error or a problem that an assertion is about is what the test expects (docs/tet.md#expectationsjson).
    result.failures = expectedFaults(result.failures, expected);
    result.failures.push(...failures);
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
