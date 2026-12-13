import ghostbusterPlayers from "../examples/ghostbuster/players.ts?raw";
import ghostbusterScenario from "../examples/ghostbuster/scenario.json?raw";
import { folderProject, type Project } from "./project";

/** GhostBuster (ts/games/ghostbuster/README.md) with ten simulated players (docs/tutorial.md). */
export function ghostbusterProject(): Project {
  const sources = import.meta.glob("../../ts/games/ghostbuster/*.ts", {
    query: "?raw",
    import: "default",
    eager: true,
  }) as Record<string, string>;
  return folderProject("GhostBuster", sources, {
    "players.ts": ghostbusterPlayers,
    "scenario.json": ghostbusterScenario,
    "game.build.json": JSON.stringify({ name: "ghostbuster", revision: 1 }),
  });
}
