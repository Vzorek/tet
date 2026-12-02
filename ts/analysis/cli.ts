import { fileURLToPath } from "node:url";
import { existsSync } from "node:fs";
import { parseArgs } from "node:util";
import ts from "typescript";
import { analyzeProgram } from "./analyzer.js";
import { formatDiagnostic, loadProject } from "./project.js";

function defaultProject(): string {
  const source = fileURLToPath(new URL("../../design/lvars/tsconfig.json", import.meta.url));
  return existsSync(source) ? source : fileURLToPath(new URL("../../../design/lvars/tsconfig.json", import.meta.url));
}

async function main(): Promise<void> {
  const { values } = parseArgs({
    options: {
      project: { type: "string", short: "p" },
      "timeout-ms": { type: "string" },
    },
  });
  const timeoutMs = values["timeout-ms"] === undefined ? undefined : Number(values["timeout-ms"]);
  if (timeoutMs !== undefined && (!Number.isSafeInteger(timeoutMs) || timeoutMs < 0)) {
    throw new Error("--timeout-ms requires a nonnegative integer.");
  }
  const { program, diagnostics: typeDiagnostics } = loadProject(values.project ?? defaultProject());
  const semanticDiagnostics = program ? await analyzeProgram(program, { timeoutMs }) : [];
  const diagnostics = [...typeDiagnostics, ...semanticDiagnostics];
  for (const diagnostic of diagnostics) {
    process.stderr.write(formatDiagnostic(diagnostic));
  }
  if (diagnostics.some(diagnostic => diagnostic.category === ts.DiagnosticCategory.Error)) {
    process.exitCode = 1;
  }
}

main().catch((error: unknown) => {
  process.stderr.write(`${error instanceof Error ? error.message : String(error)}\n`);
  process.exitCode = 1;
});
