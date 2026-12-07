import type ts from "typescript";
import type { NativeGame } from "./native-model.js";
import { layoutOf } from "./layout.js";
import { valueBytes } from "./partial-frames.js";

/**
 * Card capacities of the firmware, as C++ `bayou::device_limits` defines them (`card_*` in
 * `tet/include/bricks/tet/bayou/limits.hpp`; `device-limits.test.ts` checks that both agree).
 * Cards are NXP NTAG213, 215 and 216: four-byte pages, page 4 the persistent page, a guest class's layout from page 5.
 */
export const cardLimits = {
  firstPage: 5,
  /** Page counts of NTAG213, 215 and 216; the last five pages of each are configuration. */
  models: [45, 135, 231],
  configPages: 5,
  /** Ring entries; a slot marks the unconfirmed ones in one 32-bit word. */
  ring: 32,
  /** Bytes of one card event's ring entry: its code byte and recorded values at their widths, its game time included. */
  entryBytes: 17,
} as const;

/** A card model whose ring would hold fewer events between confirmations does not fit the class. */
export const minimumRing = 4;

/**
 * Pages of the card header and the fixed parts of a slot and a ring entry (a page of the event number, a checksum
 * page); see tet/docs/guests.md.
 */
const headerWords = 6;
const slotOverhead = 4;
const entryOverhead = 2;

/** A guest class's card layout, as the package carries it (class flag b2). */
export interface CardLayout {
  /** Bit i: hosts playing class index i may run this class. */
  hosts: number;
  /** Ring entries on each card model, NTAG213, 215 and 216; 0 where the class does not fit. */
  ring: readonly number[];
  /** Pages of the class's state bytes (tet/docs/state-layout.md#packing), the last one padded. */
  statePages: number;
  /** Monotonic fields, a u32 each after the state. */
  targets: number;
  /** Bytes in a ring entry: the event code byte and the most bytes of recorded values of any event. */
  entryBytes: number;
  /** Bit e - 1: event e is kept in the card's ring until the root confirms its report. */
  recorded: bigint;
}

export interface CardLayoutProblem {
  node?: ts.Node;
  message: string;
}

/**
 * The card layout of a guest class, or the reasons it is refused. On each model the ring takes every whole entry that
 * fits after the header and two slots, up to the firmware's ring capacity. Within the class limits every class fits an
 * NTAG216 (a `static_assert` in package.hpp), so none is refused for fitting no model.
 */
export function cardLayout(game: NativeGame): { layout?: CardLayout; problems: CardLayoutProblem[] } {
  const guest = game.guest;
  if (!guest) return { problems: [] };
  const name = game.classInfo?.name ?? "game";
  const problems: CardLayoutProblem[] = [];
  const problem = (message: string, node: ts.Node = guest.node) => problems.push({ node, message });

  if (game.requiredRoot !== "full") {
    problem(`Guest class ${name} reports through the full root's archive; declare definePackage({ root: "full", ... })`);
  }
  for (const field of [...game.fields, ...game.targets]) {
    if (field.scope === "global" || field.scope === "environment") {
      problem(`Field ${name}.${field.name} is ${field.scope}; a guest has no radio, so a guest class keeps local and neighborhood fields only`);
    }
  }

  const events = new Map(game.operations.map((operation, index) => [operation.name, index]));
  let entryBytes = 1;
  for (const operation of game.operations) {
    const bytes = 1 + valueBytes((operation.captures ?? []).filter((capture) => capture.payloadWord)) +
      (operation.timed ? 4 : 0);
    if (bytes > cardLimits.entryBytes) {
      problem(`Event ${name}.${operation.name} records ${bytes - 1} bytes; a card event holds at most ` +
        `${cardLimits.entryBytes - 1} (its game time included)`, operation.sourceNode ?? guest.node);
    }
    entryBytes = Math.max(entryBytes, bytes);
  }
  let recorded = 0n;
  game.operations.forEach((_, index) => { recorded |= 1n << BigInt(index); });
  for (const event of guest.stateOnly) {
    const index = events.get(event);
    if (index === undefined) {
      problem(`stateOnly names unknown event ${name}.${event}`);
      continue;
    }
    if (game.operations[index].contribution) {
      problem(`Event ${name}.${event} contributes to a monotonic field; its contribution must stay in the card's ring until the root confirms it`);
      continue;
    }
    recorded &= ~(1n << BigInt(index));
  }

  const stateBytes = layoutOf(game, false).bytes;
  const statePages = Math.ceil(stateBytes / 4);
  const targets = game.targets.length;
  const fixed = headerWords + 2 * (statePages + targets + slotOverhead);
  const entry = Math.ceil(Math.min(entryBytes, cardLimits.entryBytes) / 4) + entryOverhead;
  const ring = cardLimits.models.map(pages => {
    const entries = Math.min(cardLimits.ring, Math.floor((pages - cardLimits.configPages - cardLimits.firstPage - fixed) / entry));
    return entries >= minimumRing ? entries : 0;
  });
  if (problems.length) return { problems };
  return {
    layout: {
      hosts: guest.hosts.reduce((mask, host) => mask | 1 << host, 0) >>> 0,
      ring, statePages, targets, entryBytes, recorded,
    },
    problems,
  };
}

/**
 * Refusals of `host.provisions(guest)`: at most one per host class, naming a guest class that lists the host and reads
 * no setup row, since a card no row names has none.
 */
export function provisionProblems(games: readonly NativeGame[]): CardLayoutProblem[] {
  const problems: CardLayoutProblem[] = [];
  games.forEach((game, index) => {
    const [first, ...more] = game.provisions ?? [];
    const host = game.classInfo?.name ?? "game";
    for (const extra of more) problems.push({ node: extra.node, message: `Host class ${host} provisions at most one guest class` });
    if (!first) return;
    const guest = games[first.guest];
    const name = guest.classInfo?.name ?? "game";
    const message = !guest.guest ? `${name} is no guest class; a host provisions only guest classes`
      : !guest.guest.hosts.includes(index) ? `Guest class ${name} does not list ${host} among its hosts`
      : [...guest.fields, ...guest.targets].some(field => field.initializer?.kind === "bundle")
        ? `Guest class ${name} reads a setup row; a card no row names has none, so ${host} cannot provision it`
        : undefined;
    if (message) problems.push({ node: first.node, message });
  });
  return problems;
}
