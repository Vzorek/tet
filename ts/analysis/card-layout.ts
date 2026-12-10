import type ts from "typescript";
import type { GameModel } from "./game-model.js";
import { layoutOf } from "./layout.js";

/** A guest class's card layout, as the package carries it (class flag b2); see tet/docs/guests.md#card-layout. */
export interface CardLayout {
  /** Bit i: hosts playing class index i may run this class. */
  hosts: number;
  /** Pages of the class's state bytes (tet/docs/state-layout.md#packing), its monotonic fields' own components
   * included, the last one padded. */
  statePages: number;
}

export interface CardLayoutProblem {
  node?: ts.Node;
  message: string;
}

/**
 * The card layout of a guest class, or the reasons it is refused. Whether it fits a card model is the host's to check
 * (`Undersized`); within the class limits every class fits an NTAG216 (a `static_assert` in package.hpp).
 */
export function cardLayout(game: GameModel): { layout?: CardLayout; problems: CardLayoutProblem[] } {
  const guest = game.guest;
  if (!guest) return { problems: [] };
  const name = game.classInfo?.name ?? "game";
  const problems: CardLayoutProblem[] = [];
  const problem = (message: string, node: ts.Node = guest.node) => problems.push({ node, message });

  for (const field of [...game.fields, ...game.targets]) {
    if (field.scope === "global" || field.scope === "environment") {
      problem(`Field ${name}.${field.name} is ${field.scope}; a guest has no radio, so a guest class keeps local and neighborhood fields only`);
    }
  }
  if (problems.length) return { problems };
  return {
    layout: {
      hosts: guest.hosts.reduce((mask, host) => mask | 1 << host, 0) >>> 0,
      statePages: Math.ceil(layoutOf(game, true).bytes / 4),
    },
    problems,
  };
}

/**
 * Refusals of `host.provisions(guest)`: at most one per host class, naming a guest class that the host hosts and that reads
 * no setup row, since a card no row names has none; it may read the game-wide values.
 */
export function provisionProblems(games: readonly GameModel[]): CardLayoutProblem[] {
  const problems: CardLayoutProblem[] = [];
  games.forEach((game, index) => {
    const [first, ...more] = game.provisions ?? [];
    const host = game.classInfo?.name ?? "game";
    for (const extra of more) problems.push({ node: extra.node, message: `Host class ${host} provisions at most one guest class` });
    if (!first) return;
    const guest = games[first.guest];
    const name = guest.classInfo?.name ?? "game";
    const message = !guest.guest ? `${name} is no guest class; a host provisions only guest classes`
      : !guest.guest.hosts.includes(index) ? `Guest class ${name} has no onEnter with ${host}, which is none of its hosts`
      : [...guest.fields, ...guest.targets].some(field => field.initializer?.kind === "bundle" &&
          field.initializer.source !== "game")
        ? `Guest class ${name} reads a setup row; a card no row names has none, so ${host} cannot provision it`
        : undefined;
    if (message) problems.push({ node: first.node, message });
  });
  return problems;
}
