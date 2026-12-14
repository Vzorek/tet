import { existsSync } from "node:fs";
import { fileURLToPath, pathToFileURL } from "node:url";
import { resolve } from "node:path";
import type { GameCompilerHost } from "./game-compiler.js";

/**
 * The devices' JS engine, as WebAssembly: Studio's simulator (simulator), whose 32-bit words make its memory a
 * device's. From `TET_ENGINE`, the path of its `tet_simulator.js`, or where Studio's build puts it; undefined when not built.
 */
export async function loadEngine(): Promise<GameCompilerHost["loadLogic"]> {
  const built = fileURLToPath(new URL("../../../studio/public/wasm/tet_simulator.js", import.meta.url));
  const path = process.env.TET_ENGINE ? resolve(process.env.TET_ENGINE) : built;
  if (!process.env.TET_ENGINE && !existsSync(path)) return undefined;
  const engine = await (await import(pathToFileURL(path).href)).default();
  return (classes, arenaBytes, deviceType) => engine.loadLogic(classes, arenaBytes, deviceType ?? "");
}
