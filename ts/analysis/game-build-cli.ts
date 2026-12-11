import { basename, dirname, resolve } from "node:path";
import { parseArgs } from "node:util";
import ts from "typescript";
import { buildGame } from "./game-build.js";
import { formatDiagnostic } from "./project.js";

const usage = "Usage: node game-build-cli.js --project <tsconfig.json> --out-dir <directory> " +
  "[--allow-pause --paused-events discard] [--proof-limit <n>] [--name <name>] [--revision <u32>] [--adapter <class>:<device-type>=<path>]...";

/** `class:device-type=path`; device adapters normally come from definePackage, this flag serves tests. */
function adapterFlag(value: string): { className: string; deviceType: string; path: string } {
  const match = /^([^:=]+):([^=]+)=(.+)$/.exec(value);
  if (!match) throw Error(`--adapter expects <class>:<device-type>=<path>, got "${value}"`);
  return { className: match[1], deviceType: match[2], path: resolve(match[3]) };
}

async function main(): Promise<void> {
  const { values } = parseArgs({
    options: {
      project: { type: "string", short: "p" }, "out-dir": { type: "string" }, "proof-limit": { type: "string" },
      name: { type: "string" }, revision: { type: "string" },
      adapter: { type: "string", multiple: true }, "allow-pause": { type: "boolean" }, "paused-events": { type: "string" },
    },
  });
  if (!values.project || !values["out-dir"]) throw new Error(usage);
  const limit = values["proof-limit"];
  const resourceLimit = limit === undefined ? undefined : Number(limit);
  if (limit !== undefined && (!/^\d+$/.test(limit) || !Number.isSafeInteger(resourceLimit))) {
    throw new Error("--proof-limit requires a nonnegative integer.");
  }
  if (values["paused-events"] !== undefined && values["paused-events"] !== "discard") {
    throw new Error("--paused-events must be discard");
  }
  const revision = values.revision === undefined ? 1 : Number(values.revision);
  if (!Number.isInteger(revision) || revision < 0 || revision > 0xffff_ffff) throw Error("--revision requires a u32");
  const result = await buildGame(values.project, values["out-dir"], {
    resourceLimit,
    package: {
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
