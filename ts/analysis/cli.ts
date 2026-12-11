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
      "proof-limit": { type: "string" },
    },
  });
  const resourceLimit = values["proof-limit"] === undefined ? undefined : Number(values["proof-limit"]);
  if (resourceLimit !== undefined && (!Number.isSafeInteger(resourceLimit) || resourceLimit < 0)) {
    throw new Error("--proof-limit requires a nonnegative integer.");
  }
  const { program, diagnostics: typeDiagnostics } = loadProject(values.project ?? defaultProject());
  const semanticDiagnostics = program ? await analyzeProgram(program, { resourceLimit }) : [];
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
