import { basename, dirname, resolve } from "node:path";
import { parseArgs } from "node:util";
import ts from "typescript";
import { buildGame } from "./game-build.js";
import { formatSizes } from "./package-size.js";
import { formatDiagnostic } from "./project.js";
import { errorsDocs, internalCode, internalMessage } from "./game-diagnostics.js";

const usage = "Usage: node game-build-cli.js --project <tsconfig.json> --out-dir <directory> " +
  "[--proof-limit <n>] [--name <name>] [--revision <u32>] [--adapter <class>:<device-type>=<path>]...";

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
      adapter: { type: "string", multiple: true },
    },
  });
  if (!values.project || !values["out-dir"]) throw new Error(usage);
  const limit = values["proof-limit"];
  const resourceLimit = limit === undefined ? undefined : Number(limit);
  if (limit !== undefined && (!/^\d+$/.test(limit) || !Number.isSafeInteger(resourceLimit))) {
    throw new Error("--proof-limit requires a nonnegative integer.");
  }
  const revision = values.revision === undefined ? 1 : Number(values.revision);
  if (!Number.isInteger(revision) || revision < 0 || revision > 0xffff_ffff) throw Error("--revision requires a u32");
  const options = {
    resourceLimit,
    package: {
      name: values.name ?? basename(dirname(resolve(values.project))), revision,
      adapters: (values.adapter ?? []).map(adapterFlag),
    },
  };
  let result: Awaited<ReturnType<typeof buildGame>>;
  try {
    result = await buildGame(values.project, values["out-dir"], options);
  } catch (error) {
    // A failure inside the build is Tet's, not the game's (docs/errors.md#game1099).
    process.stderr.write(`error GAME${internalCode}: ${internalMessage(error)}\n  see ${errorsDocs(internalCode, "GAME")}\n`);
    process.exitCode = 1;
    return;
  }
  if (result.layouts) process.stdout.write(`${result.layouts}\n`);
  if (result.sizes) process.stdout.write(`${formatSizes(result.sizes)}\n`);
  if (result.flow) process.stdout.write(`${result.flow}\n`);
  for (const diagnostic of result.diagnostics) process.stderr.write(formatDiagnostic(diagnostic));
  // What `tet-ignore` comments quieted, one line each, so that it stays in sight.
  for (const diagnostic of result.ignored ?? []) {
    process.stderr.write(formatDiagnostic(diagnostic).split("\n")[0].replace(/: (warning|message|suggestion) GAME/, ": ignored GAME") + "\n");
  }
  if (result.diagnostics.some(diagnostic => diagnostic.category === ts.DiagnosticCategory.Error)) process.exitCode = 1;
}

main().catch((error: unknown) => {
  process.stderr.write(`${error instanceof Error ? error.message : String(error)}\n`);
  process.exitCode = 1;
});
