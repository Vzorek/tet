import { parseArgs } from "node:util";
import ts from "typescript";
import { buildNativeGame } from "./native-game.js";
import { formatDiagnostic } from "./project.js";

async function main(): Promise<void> {
  const { values } = parseArgs({
    options: { project: { type: "string", short: "p" }, "out-dir": { type: "string" }, "timeout-ms": { type: "string" } },
  });
  if (!values.project || !values["out-dir"]) {
    throw new Error("Usage: node native-build-cli.js --project <tsconfig.json> --out-dir <directory> [--timeout-ms <ms>]");
  }
  const timeout = values["timeout-ms"];
  const timeoutMs = timeout === undefined ? undefined : Number(timeout);
  if (timeout !== undefined && (!/^\d+$/.test(timeout) || !Number.isSafeInteger(timeoutMs))) {
    throw new Error("--timeout-ms requires a nonnegative integer.");
  }
  const result = await buildNativeGame(values.project, values["out-dir"], { timeoutMs });
  for (const diagnostic of result.diagnostics) process.stderr.write(formatDiagnostic(diagnostic));
  if (result.diagnostics.some(diagnostic => diagnostic.category === ts.DiagnosticCategory.Error)) process.exitCode = 1;
}

main().catch((error: unknown) => {
  process.stderr.write(`${error instanceof Error ? error.message : String(error)}\n`);
  process.exitCode = 1;
});
