import { basename, dirname, resolve } from "node:path";
import { parseArgs } from "node:util";
import ts from "typescript";
import { buildNativeGame } from "./native-game.js";
import { formatDiagnostic } from "./project.js";

const usage = "Usage: node native-build-cli.js --project <tsconfig.json> --out-dir <directory> [--backend native|runtime] " +
  "[--allow-pause --paused-events discard] [--timeout-ms <ms>] [--name <name>] [--revision <u32>] [--adapter <class>:<device-type>=<path>]...";

/** `class:device-type=path`; device adapters normally come from definePackage, this flag serves tests. */
function adapterFlag(value: string): { className: string; deviceType: string; path: string } {
  const match = /^([^:=]+):([^=]+)=(.+)$/.exec(value);
  if (!match) throw Error(`--adapter expects <class>:<device-type>=<path>, got "${value}"`);
  return { className: match[1], deviceType: match[2], path: resolve(match[3]) };
}

async function main(): Promise<void> {
  const { values } = parseArgs({
    options: {
      project: { type: "string", short: "p" }, "out-dir": { type: "string" }, "timeout-ms": { type: "string" },
      backend: { type: "string" }, name: { type: "string" }, revision: { type: "string" },
      adapter: { type: "string", multiple: true }, "allow-pause": { type: "boolean" }, "paused-events": { type: "string" },
    },
  });
  if (!values.project || !values["out-dir"]) throw new Error(usage);
  const timeout = values["timeout-ms"];
  const timeoutMs = timeout === undefined ? undefined : Number(timeout);
  if (timeout !== undefined && (!/^\d+$/.test(timeout) || !Number.isSafeInteger(timeoutMs))) {
    throw new Error("--timeout-ms requires a nonnegative integer.");
  }
  if (values.backend !== undefined && values.backend !== "native" && values.backend !== "runtime") {
    throw new Error("--backend must be native or runtime");
  }
  if (values["paused-events"] !== undefined && values["paused-events"] !== "discard") {
    throw new Error("--paused-events must be discard");
  }
  const revision = values.revision === undefined ? 1 : Number(values.revision);
  if (!Number.isInteger(revision) || revision < 0 || revision > 0xffff_ffff) throw Error("--revision requires a u32");
  const result = await buildNativeGame(values.project, values["out-dir"], {
    timeoutMs, backend: values.backend as "native" | "runtime" | undefined,
    runtimePackage: {
      name: values.name ?? basename(dirname(resolve(values.project))), revision,
      allowPause: values["allow-pause"], pausedEvents: values["paused-events"] as "discard" | undefined,
      adapters: (values.adapter ?? []).map(adapterFlag),
    },
  });
  if (result.layouts) process.stdout.write(`${result.layouts}\n`);
  for (const diagnostic of result.diagnostics) process.stderr.write(formatDiagnostic(diagnostic));
  if (result.diagnostics.some(diagnostic => diagnostic.category === ts.DiagnosticCategory.Error)) process.exitCode = 1;
}

main().catch((error: unknown) => {
  process.stderr.write(`${error instanceof Error ? error.message : String(error)}\n`);
  process.exitCode = 1;
});
