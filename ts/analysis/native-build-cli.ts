import { readFile } from "node:fs/promises";
import { basename, dirname, resolve } from "node:path";
import { parseArgs } from "node:util";
import ts from "typescript";
import { buildNativeGame } from "./native-game.js";
import { formatDiagnostic } from "./project.js";

async function main(): Promise<void> {
  const { values } = parseArgs({
    options: { project: { type: "string", short: "p" }, "out-dir": { type: "string" }, "timeout-ms": { type: "string" }, backend: { type: "string" }, name: { type: "string" }, revision: { type: "string" }, hardware: { type: "string" }, adapter: { type: "string" }, "paused-events": { type: "string" } },
  });
  if (!values.project || !values["out-dir"]) {
    throw new Error("Usage: node native-build-cli.js --project <tsconfig.json> --out-dir <directory> [--backend native|runtime] [--paused-events keep|discard] [--timeout-ms <ms>] [--name <name> --revision <u32> --hardware <type> --adapter <script.js>]");
  }
  const timeout = values["timeout-ms"];
  const timeoutMs = timeout === undefined ? undefined : Number(timeout);
  if (timeout !== undefined && (!/^\d+$/.test(timeout) || !Number.isSafeInteger(timeoutMs))) {
    throw new Error("--timeout-ms requires a nonnegative integer.");
  }
  if (values.backend !== undefined && values.backend !== "native" && values.backend !== "runtime") {
    throw new Error("--backend must be native or runtime");
  }
  if (values["paused-events"] !== undefined && values["paused-events"] !== "keep" && values["paused-events"] !== "discard") {
    throw new Error("--paused-events must be keep or discard");
  }
  const revision = values.revision === undefined ? 1 : Number(values.revision);
  if (!Number.isInteger(revision) || revision < 0 || revision > 0xffff_ffff) throw Error("--revision requires a u32");
  const result = await buildNativeGame(values.project, values["out-dir"], {
    timeoutMs, backend: values.backend as "native" | "runtime" | undefined,
    runtimePackage: {
      name: values.name ?? basename(dirname(resolve(values.project))), revision,
      hardware: values.hardware ?? "generic",
      pausedEvents: values["paused-events"] as "keep" | "discard" | undefined,
      adapterSource: values.adapter ? await readFile(values.adapter, "utf8") : undefined,
    },
  });
  for (const diagnostic of result.diagnostics) process.stderr.write(formatDiagnostic(diagnostic));
  if (result.diagnostics.some(diagnostic => diagnostic.category === ts.DiagnosticCategory.Error)) process.exitCode = 1;
}

main().catch((error: unknown) => {
  process.stderr.write(`${error instanceof Error ? error.message : String(error)}\n`);
  process.exitCode = 1;
});
