import type ts from "typescript";
import { defaultAdvertiseEvery, defaultLeaveAfter } from "./device-class.js";
import { fieldWidth, targetWidth } from "./layout.js";
import { ownComponents } from "./runtime-game.js";
import type { DistanceThreshold, GameModel, NeighborhoodDeclaration } from "./game-model.js";

/** Warning: a pair's leave time is under three of its neighbor class's advertisement periods, or names no interaction. */
export const neighborhoodTimingCode = 1014;

/** What the package records for one class, by class index; see tet/docs/neighborhood-interactions.md. */
export interface ClassNeighborhood {
  /** Set when another class hears this one: its advertisement period, and the values it advertises. */
  advertise?: { periodMs: number; values: AdvertisedValue[] };
  /** The classes this one hears, by class index, ascending, with the leave time of each. */
  listens: { classIndex: number; leaveMs: number }[];
}

/**
 * A value a class's beacon carries: the field code `api.field` and `api.target` register, its width in the state and
 * its declared minimum. A beacon holds them in the order its logic numbers values (scalar fields, then own LVar
 * components), so their offsets follow from the widths.
 */
export interface AdvertisedValue { code: number; width: number; min: number }

export interface NeighborhoodPlan {
  classes: ClassNeighborhood[];
  distance: DistanceThreshold[];
  warnings: { node?: ts.Node; message: string }[];
}

/** Class indexes whose neighborhood fields `game` reads, or whose devices it counts or binds. */
function heardClasses(game: GameModel): Set<number> {
  const heard = new Set<number>();
  for (const operation of game.operations) {
    for (const capture of operation.captures ?? []) {
      const kind = capture.observe?.kind;
      if (kind === "neighborhoodMax" || kind === "neighborhoodSum") heard.add((capture.observe!.code >>> 16) - 1);
      if (kind === "neighbor" || kind === "neighborhoodCount") heard.add(capture.observe!.code);
    }
  }
  return heard;
}

/**
 * The values a class advertises: its neighborhood-scope scalar fields that a resident reads over the radio
 * (`Field.advertised`) and, on the partial-root runtime (`partial`), its neighborhood LVars' own components, which start
 * at 0. A full root keeps LVars in its stable ledger instead.
 */
export function advertisedValues(game: GameModel, partial: boolean): AdvertisedValue[] {
  const values = game.fields.flatMap((field, index) => field.scope !== "neighborhood" || field.advertised === false ? [] : [{
    code: (field.ownerClass ?? 0) * 65536 + (field.fieldCode ?? index + 1), width: fieldWidth(field),
    min: field.min ?? 0,
  }]);
  (partial ? ownComponents(game) : []).forEach(target => {
    const item = game.targets[target];
    if (item.scope === "neighborhood") {
      values.push({ code: (item.ownerClass ?? 0) * 65536 + (item.fieldCode ?? target + 1),
        width: targetWidth(item), min: 0 });
    }
  });
  return values;
}

/**
 * Decides who advertises and who keeps a neighbor table, and each interaction's timing. A
 * class keeps a table only if it reads another class's neighborhood values or binds its devices; a class advertises only
 * if some class reads or binds it, at the shortest period any pair it is the neighbor in asks for. A pair's leave time is its own, or the
 * game-wide default.
 */
export function neighborhoodPlan(games: readonly GameModel[], partial: (game: GameModel) => boolean): NeighborhoodPlan {
  const declared: NeighborhoodDeclaration = games[0]?.package?.neighborhood
    ?? { advertiseEvery: defaultAdvertiseEvery, leaveAfter: defaultLeaveAfter, pairs: [], distance: [] };
  const names = games.map(game => game.classInfo?.name ?? "game");
  // A guest has no radio: its visit, not the air, makes it and its host neighbors (guests.md).
  const heard = games.map(game => new Set(game.guest ? [] : [...heardClasses(game)].filter(index => !games[index]?.guest)));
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
    return { ...(every !== undefined ? { advertise: { periodMs: every, values: advertisedValues(game, partial(game)) } } : {}), listens };
  });

  return { classes, distance: declared.distance, warnings };
}
