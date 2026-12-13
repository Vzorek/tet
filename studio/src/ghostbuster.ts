import { folderProject, type Project } from "./project";

/**
 * GhostBuster (ts/games/ghostbuster/README.md) on semaphores, with ten simulated players (docs/tutorial.md): the folder's
 * own files, which `tet test` plays too.
 */
export function ghostbusterProject(): Project {
  const sources = import.meta.glob("../../ts/games/ghostbuster/*.{ts,json}", {
    query: "?raw",
    import: "default",
    eager: true,
  }) as Record<string, string>;
  return folderProject("GhostBuster", sources, {
    "players.ts": sources["../../ts/games/ghostbuster/players.ts"],
    "game.build.json": JSON.stringify({ name: "ghostbuster", revision: 1 }),
  });
}
