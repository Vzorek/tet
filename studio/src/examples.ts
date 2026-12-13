import { ghostbusterProject } from "./ghostbuster";
import { exampleProject, folderProject, type Project } from "./project";

/** A game that Studio carries, to open beside the projects (docs/tutorial.md#examples). */
export interface Example {
  id: string;
  name: string;
  /** What its item in File → Open example shows before the name. */
  icon: string;
  /** What pointing at its item says. */
  title: string;
  project(): Project;
}

/** Snake for one Logic board (ts/games/snake): the folder's own files, its setup among them. */
export function snakeProject(): Project {
  const sources = import.meta.glob("../../ts/games/snake/*.{ts,json}", {
    query: "?raw",
    import: "default",
    eager: true,
  }) as Record<string, string>;
  return folderProject("Snake", sources);
}

export const examples: readonly Example[] = [
  {
    id: "ghostbuster",
    name: "GhostBuster",
    icon: "👻",
    title: "GhostBuster: charge every artefact at once, on semaphores with ten simulated players",
    project: ghostbusterProject,
  },
  {
    id: "snake",
    name: "Snake",
    icon: "🐍",
    title: "Snake, for one Logic board",
    project: snakeProject,
  },
  {
    id: "discovery-trail",
    name: "Discovery trail",
    icon: "🧭",
    title: "Discovery trail, the small game of a new project",
    project: exampleProject,
  },
];
