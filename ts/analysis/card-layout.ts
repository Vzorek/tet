import type ts from "typescript";
import type { NativeGame } from "./native-model.js";
import { layoutOf } from "./layout.js";
import { valueBytes } from "./partial-frames.js";

/**
 * Card capacities of the firmware, as C++ `bayou::device_limits` defines them (`card_*` in
 * `tet/include/bricks/tet/bayou/limits.hpp`; `device-limits.test.ts` checks that both agree).
 * Cards are the routing game's MIFARE Ultralight / NTAG cards: four-byte pages, user pages 4 to 100.
 */
export const cardLimits = {
  firstPage: 4,
  pages: 97,
  /** Ring entries; a slot marks the unconfirmed ones in one 32-bit word. */
  ring: 32,
  /** Bytes of one card event's ring entry: its code byte and recorded values at their widths, its game time included. */
  entryBytes: 17,
} as const;

/** The build refuses a guest class whose ring would hold fewer events between confirmations. */
export const minimumRing = 4;

/**
 * Pages of the card header and the fixed parts of a slot and a ring entry (a page of event number and host, a checksum
 * page); see tet/docs/guests.md.
 */
const headerWords = 7;
const slotOverhead = 4;
const entryOverhead = 2;

/** A guest class's card layout, as package v4 carries it (class flag b2). */
export interface CardLayout {
  /** Bit i: hosts playing class index i may run this class. */
  hosts: number;
  firstPage: number;
  pages: number;
  ring: number;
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

/** Bytes each part of a card takes, for diagnostics and documentation. */
export function cardBytes(layout: CardLayout) {
  const slot = (layout.statePages + layout.targets + slotOverhead) * 4;
  const entry = (Math.ceil(layout.entryBytes / 4) + entryOverhead) * 4;
  return { header: headerWords * 4, slot, entry, ring: layout.ring * entry, total: headerWords * 4 + 2 * slot + layout.ring * entry };
}

/**
 * The card layout of a guest class, or the reasons it does not fit a card. The ring takes every whole entry that fits
 * after the header and two slots, up to the firmware's ring capacity.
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
    if (field.initializer?.kind === "bundle") {
      problem(`Field ${name}.${field.name} reads a setup row; a guest has none. Use a literal or setup.random`);
    }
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
  const ring = Math.max(0, Math.min(cardLimits.ring, Math.floor((cardLimits.pages - fixed) / entry)));
  if (fixed > cardLimits.pages) {
    problem(`Guest class ${name} needs ${fixed} card pages for its header and two state slots of ${stateBytes} B and ` +
      `${targets} monotonic fields; a card has ${cardLimits.pages} (pages ${cardLimits.firstPage} to ` +
      `${cardLimits.firstPage + cardLimits.pages - 1})`);
  } else if (recorded && ring < minimumRing) {
    problem(`Guest class ${name} leaves room for ${ring} ring events of ${entry * 4} bytes; at least ${minimumRing} are needed ` +
      `between confirmations. Use fewer fields, smaller inputs, or stateOnly events`);
  }
  if (problems.length) return { problems };
  return {
    layout: {
      hosts: guest.hosts.reduce((mask, host) => mask | 1 << host, 0) >>> 0,
      firstPage: cardLimits.firstPage, pages: cardLimits.pages, ring: recorded ? ring : 0,
      statePages, targets, entryBytes, recorded,
    },
    problems,
  };
}
