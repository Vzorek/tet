import { createHash } from "node:crypto";
import { writeFileSync } from "node:fs";
import { mkdir, readFile, readdir, writeFile } from "node:fs/promises";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import fc from "fast-check";
import { enginePath } from "./harness.js";
import { properties, type Property } from "./properties.js";

// The property-based tests of the compiler, by hand: `npm run test:pbt [-- <property> ...]`
// (docs/development.md#property-based-tests-of-the-compiler). `TET_PBT_RUNS` games each (100), `TET_PBT_MINUTES` at most
// so long each, `TET_PBT_SEED` to repeat a run. Each failure is shrunk, printed, and saved in test/fixtures/pbt/, which
// the compiler's tests replay.

export const fixtures = fileURLToPath(new URL("../../../test/fixtures/pbt/", import.meta.url));

/** A saved failing case: the property, the value its check failed on, and how it was found. */
export interface Fixture {
  property: string;
  /** What the check said, when it was found. */
  found: string;
  seed: number;
  path?: string;
  /** A finding not yet fixed, by its name: the replay expects it to fail still, and says so. */
  known?: string;
  value: unknown;
}

export async function readFixtures(): Promise<{ file: string; fixture: Fixture }[]> {
  const names = await readdir(fixtures).catch(() => [] as string[]);
  return Promise.all(names.filter(name => name.endsWith(".json")).sort()
    .map(async file => ({ file, fixture: JSON.parse(await readFile(join(fixtures, file), "utf8")) as Fixture })));
}

/** Runs a property; when it fails, returns the saved fixture's file of its shrunk failure, or "" unsaved. */
export async function runProperty<T>(property: Property<T>, options: { runs: number; seed: number; minutes?: number; save: boolean; log?: (line: string) => void }) {
  const log = options.log ?? (line => process.stdout.write(line + "\n"));
  const started = Date.now();
  // TET_PBT_VERBOSE=1: how long each game took, and whether it held.
  const verbose = process.env.TET_PBT_VERBOSE === "1";
  // TET_PBT_CURRENT=<file>: each case is written there before it runs, to find a case that never ends.
  const current = process.env.TET_PBT_CURRENT;
  const check = async (value: T) => {
    if (current) writeFileSync(current, JSON.stringify(value, null, 1));
    const at = Date.now();
    try {
      await property.check(value);
      if (verbose) log(`  ${property.name} held, ${Date.now() - at} ms`);
    } catch (error) {
      if (verbose) log(`  ${property.name} failed, ${Date.now() - at} ms: ${(error as Error).message.split("\n")[0]}`);
      throw error;
    }
  };
  const details = await fc.check(fc.asyncProperty(property.arbitrary(), check), {
    numRuns: options.runs, seed: options.seed, endOnFailure: false,
    ...options.minutes ? { interruptAfterTimeLimit: options.minutes * 60_000, markInterruptAsFailure: false } : {},
    ...process.env.TET_PBT_SHRINK === "0" ? { endOnFailure: true } : {},
  });
  const seconds = ((Date.now() - started) / 1000).toFixed(0);
  if (!details.failed) {
    log(`ok ${property.name}: ${details.numRuns} runs, ${details.numSkips} skipped, ${seconds} s${details.interrupted ? " (time limit)" : ""}`);
    return undefined;
  }
  const value = details.counterexample![0];
  const cause = "errorInstance" in details ? details.errorInstance : undefined;
  const error = cause instanceof Error ? cause.message : String(cause ?? "too many skips or interrupted");
  log(`FAILED ${property.name} after ${details.numRuns} runs, ${details.numShrinks} shrinks, ${seconds} s; seed ${details.seed}, path ${details.counterexamplePath}`);
  log(error);
  if (!options.save) return "";
  const fixture: Fixture = { property: property.name, found: error.split("\n")[0], seed: details.seed, path: details.counterexamplePath ?? undefined,
    // TET_PBT_FINDING names the finding a failure is, when it is saved on purpose before the fix.
    ...process.env.TET_PBT_FINDING ? { known: process.env.TET_PBT_FINDING } : {}, value };
  const text = JSON.stringify(fixture, null, 1) + "\n";
  const file = `${property.name}-${createHash("sha256").update(JSON.stringify(value)).digest("hex").slice(0, 10)}.json`;
  await mkdir(fixtures, { recursive: true });
  await writeFile(join(fixtures, file), text);
  log(`saved test/fixtures/pbt/${file}`);
  return file;
}

async function main(): Promise<void> {
  const runs = Number(process.env.TET_PBT_RUNS ?? 100);
  const minutes = process.env.TET_PBT_MINUTES ? Number(process.env.TET_PBT_MINUTES) : undefined;
  const seed = process.env.TET_PBT_SEED ? Number(process.env.TET_PBT_SEED) : Date.now() % 2 ** 31;
  const names = process.argv.slice(2);
  const chosen = names.length ? properties.filter(item => names.includes(item.name)) : properties;
  if (names.length && chosen.length !== names.length) {
    throw new Error(`Unknown property; there are: ${properties.map(item => item.name).join(", ")}`);
  }
  process.stdout.write(`seed ${seed}, ${runs} runs${minutes ? `, at most ${minutes} min` : ""} a property\n`);
  let failed = 0;
  for (const property of chosen) {
    if (property.engine && !enginePath()) {
      process.stdout.write(`skipped ${property.name}: the devices' engine is not built (TET_ENGINE)\n`);
      continue;
    }
    if (await runProperty(property, { runs, seed, minutes, save: process.env.TET_PBT_SAVE !== "0" }) !== undefined) failed++;
  }
  process.exitCode = failed ? 1 : 0;
}

if (process.argv[1] && fileURLToPath(import.meta.url) === process.argv[1]) await main();
