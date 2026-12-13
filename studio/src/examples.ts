import { ghostbusterProject } from "./ghostbuster";
import { exampleProject, folderProject, type Project } from "./project";

/** A game that Studio carries, to open beside the projects, or in the folder of `tet studio` (docs/tutorial.md#examples). */
export interface Example {
  id: string;
  name: string;
  /** What its item in File → Open example shows before the name. */
  icon: string;
  /** What pointing at its item says. */
  title: string;
  project(): Project;
}

// The example folders' files, as Studio is built with them: its build carries them, and so does `tet`, which serves that build.
const folders = import.meta.glob(
  [
    "../../ts/games/snake/*.{ts,json}",
    "../../ts/games/routing-game/*.{ts,json}",
    "../../ts/games/flag-race/*.{ts,json}",
    "../../ts/games/chords/*.{ts,json}",
    "../../ts/games/card-trucks/*.{ts,json}",
  ],
  { query: "?raw", import: "default", eager: true },
) as Record<string, string>;

/** The game folder `ts/games/<folder>` as a project called `name`, its game called `<folder>` unless its `game.build.json` says otherwise. */
function gameFolder(folder: string, name: string): Project {
  const sources = Object.fromEntries(
    Object.entries(folders).filter(([path]) => path.startsWith(`../../ts/games/${folder}/`)),
  );
  const own = sources[`../../ts/games/${folder}/game.build.json`];
  const players = sources[`../../ts/games/${folder}/players.ts`];
  return folderProject(name, sources, {
    "game.build.json": own ?? JSON.stringify({ name: folder, revision: 1 }, null, 2) + "\n",
    ...(players !== undefined && { "players.ts": players }),
  });
}

/** Snake for one Logic board (ts/games/snake): the folder's own files, its setup among them. */
export function snakeProject(): Project {
  return gameFolder("snake", "Snake");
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
    id: "routing-game",
    name: "Routing game",
    icon: "🚚",
    title: "Routing game: trucks on NFC cards carry cargo from router to router until the sink wins, in a round of set length",
    project: () => gameFolder("routing-game", "Routing game"),
  },
  {
    id: "flag-race",
    name: "Flag race",
    icon: "🚩",
    title: "Flag race: teams carry the flag and score, and the first with 10 points claims the win; a partial root",
    project: () => gameFolder("flag-race", "Flag race"),
  },
  {
    id: "chords",
    name: "Chords",
    icon: "🎵",
    title: "Chords: buttons pressed together are one event with a parameter, on any device or a Logic board",
    project: () => gameFolder("chords", "Chords"),
  },
  {
    id: "card-trucks",
    name: "Card trucks",
    icon: "🃏",
    title: "Card trucks: trucks are NFC cards that boxes host, and they catch up with the office's shifts at each visit",
    project: () => gameFolder("card-trucks", "Card trucks"),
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
