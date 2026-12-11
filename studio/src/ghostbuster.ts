import ghostbusterPlayers from "../examples/ghostbuster/players.ts?raw";
import ghostbusterScenario from "../examples/ghostbuster/scenario.json?raw";
import type { Project } from "./project";

/** GhostBuster with ten simulated players (tet/docs/simulator-example.md). */
export function ghostbusterProject(): Project {
  const sources = import.meta.glob("../../tet/ts/games/ghostbuster/*.ts", {
    query: "?raw",
    import: "default",
    eager: true,
  }) as Record<string, string>;
  const files: Record<string, string> = {
    "players.ts": ghostbusterPlayers,
    "scenario.json": ghostbusterScenario,
    "game.build.json": JSON.stringify({ name: "ghostbuster", revision: 1 }),
  };
  for (const [path, text] of Object.entries(sources))
    files[path.split("/").pop()!] = text.replaceAll(
      "../authoring.js",
      "./authoring.js",
    );
  return { version: 1, name: "GhostBuster", active: "players.ts", files };
}
