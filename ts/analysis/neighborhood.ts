import type ts from "typescript";
import { defaultAdvertiseEvery, defaultLeaveAfter } from "./device-class.js";
import type { DistanceThreshold, NativeGame, NeighborhoodDeclaration } from "./native-model.js";

/** Warning: a pair's leave time is under three of its neighbor class's advertisement periods, or names no interaction. */
export const neighborhoodTimingCode = 1014;

/** What the package records for one class, by class index; see tet/docs/neighborhood-interactions.md. */
export interface ClassNeighborhood {
  /** Set when another class hears this one: its advertisement period, and how many values it advertises. */
  advertise?: { periodMs: number; values: number };
  /** The classes this one hears, by class index, ascending, with the leave time of each. */
  listens: { classIndex: number; leaveMs: number }[];
}

export interface NeighborhoodPlan {
  classes: ClassNeighborhood[];
  distance: DistanceThreshold[];
  warnings: { node?: ts.Node; message: string }[];
}

/**
 * Class indexes whose neighborhood fields `game` reads, with `observe.neighborhood`, or whose devices it binds, or whose
 * transactions it responds to: a responder hears its initiators so that it resends an accept only while one is near.
 */
export function heardClasses(game: NativeGame): Set<number> {
  const heard = new Set<number>();
  for (const operation of game.operations) {
    for (const capture of operation.captures ?? []) {
      const kind = capture.observe?.kind;
      if (kind === "neighborhoodMax" || kind === "neighborhoodSum") heard.add((capture.observe!.code >>> 16) - 1);
      if (kind === "neighbor") heard.add(capture.observe!.code);
    }
  }
  for (const part of game.transactions ?? []) {
    if (part.role === "responder") heard.add(part.counterpart);
  }
  return heard;
}

/** Neighborhood values a class advertises: its neighborhood-scope state fields, then its monotonic ones. */
export function advertisedValues(game: NativeGame): number {
  return [...game.fields, ...game.targets].filter(item => item.scope === "neighborhood").length;
}

/**
 * Decides who advertises and who keeps a neighbor table, and each interaction's timing. A
 * class keeps a table only if it reads another class's neighborhood values or binds its devices; a class advertises only
 * if some class reads or binds it, at the shortest period any pair it is the neighbor in asks for. A pair's leave time is its own, or the
 * game-wide default.
 */
export function neighborhoodPlan(games: readonly NativeGame[]): NeighborhoodPlan {
  const declared: NeighborhoodDeclaration = games[0]?.package?.neighborhood
    ?? { advertiseEvery: defaultAdvertiseEvery, leaveAfter: defaultLeaveAfter, pairs: [], distance: [] };
  const names = games.map(game => game.classInfo?.name ?? "game");
  const heard = games.map(heardClasses);
  const pair = (listener: number, neighbor: number) =>
    declared.pairs.find(item => item.listener === names[listener] && item.neighbor === names[neighbor]);
  const warnings: NeighborhoodPlan["warnings"] = [];

  for (const item of declared.pairs) {
    const listener = names.indexOf(item.listener);
    const neighbor = names.indexOf(item.neighbor);
    if (!heard[listener]?.has(neighbor)) {
      warnings.push({ node: item.node, message: `The neighborhood pair ${item.listener} hearing ${item.neighbor} has no ` +
        `effect: ${item.listener} neither reads nor binds ${item.neighbor}.` });
    }
  }

  const period = games.map((_, neighbor) => {
    const periods = heard.flatMap((classes, listener) =>
      classes.has(neighbor) ? [pair(listener, neighbor)?.advertiseEvery ?? declared.advertiseEvery] : []);
    return periods.length ? Math.min(...periods) : undefined;
  });

  const classes = games.map((game, index): ClassNeighborhood => {
    const listens = [...heard[index]].sort((a, b) => a - b).map(neighbor => {
      const leaveMs = pair(index, neighbor)?.leaveAfter ?? declared.leaveAfter;
      const every = period[neighbor]!;
      if (leaveMs < 3 * every) {
        warnings.push({ node: pair(index, neighbor)?.node ?? declared.node, message: `${names[index]} takes a ` +
          `${names[neighbor]} to have left after ${leaveMs} ms, under three of its ${every} ms advertisement periods: ` +
          "one lost advertisement would often look like leaving." });
      }
      return { classIndex: neighbor, leaveMs };
    });
    const every = period[index];
    return { ...(every !== undefined ? { advertise: { periodMs: every, values: advertisedValues(game) } } : {}), listens };
  });

  return { classes, distance: declared.distance, warnings };
}
