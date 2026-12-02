import type ts from "typescript";
import type { NativeGame } from "./native-model.js";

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
  /** Event code plus recorded input words of one card event; a reader's report adds three words of its own. */
  payloadWords: 5,
} as const;

/** The build refuses a proxied class whose ring would hold fewer events between confirmations. */
export const minimumRing = 4;

/** Words of the card header and the fixed parts of a slot and a ring entry; see tet/docs/proxied-devices.md. */
const headerWords = 7;
const slotOverhead = 4;
const entryOverhead = 3;

/** A proxied class's card layout, as package v4 carries it (class flag b2). */
export interface CardLayout {
  /** Bit i: readers playing class index i may run this class. */
  hosts: number;
  firstPage: number;
  pages: number;
  ring: number;
  fields: number;
  targets: number;
  /** Payload words in a ring entry: the event code and the most recorded input words of any event. */
  entryWords: number;
  /** Bit e - 1: event e is kept in the card's ring until the root confirms its report. */
  recorded: bigint;
}

export interface CardLayoutProblem {
  node?: ts.Node;
  message: string;
}

/** Bytes each part of a card takes, for diagnostics and documentation. */
export function cardBytes(layout: CardLayout) {
  const slot = (layout.fields + layout.targets + slotOverhead) * 4;
  const entry = (layout.entryWords + entryOverhead) * 4;
  return { header: headerWords * 4, slot, entry, ring: layout.ring * entry, total: headerWords * 4 + 2 * slot + layout.ring * entry };
}

/**
 * The card layout of a proxied class, or the reasons it does not fit a card. The ring takes every whole entry that fits
 * after the header and two slots, up to the firmware's ring capacity.
 */
export function cardLayout(game: NativeGame): { layout?: CardLayout; problems: CardLayoutProblem[] } {
  const proxied = game.proxied;
  if (!proxied) return { problems: [] };
  const name = game.classInfo?.name ?? "game";
  const problems: CardLayoutProblem[] = [];
  const problem = (message: string, node: ts.Node = proxied.node) => problems.push({ node, message });

  if (game.requiredRoot !== "full") {
    problem(`Proxied class ${name} reports through the full root's archive; declare definePackage({ root: "full", ... })`);
  }
  for (const field of [...game.fields, ...game.targets]) {
    if (field.initializer?.kind === "bundle") {
      problem(`Field ${name}.${field.name} reads a setup row; a card has none. Use a literal or setup.random`);
    }
    if (field.scope === "global" || field.scope === "environment") {
      problem(`Field ${name}.${field.name} is ${field.scope}; a card has no radio, so a proxied class keeps local and neighborhood fields only`);
    }
  }

  const events = new Map(game.operations.map((operation, index) => [operation.name, index]));
  let entryWords = 1;
  for (const operation of game.operations) {
    const inputs = (operation.captures ?? []).reduce((sum, capture) => sum + (capture.payloadWord ? capture.count : 0), 0);
    const words = 1 + inputs + (operation.timed ? 1 : 0);
    if (words > cardLimits.payloadWords) {
      problem(`Event ${name}.${operation.name} records ${words - 1} words; a card event holds at most ` +
        `${cardLimits.payloadWords - 1} (its game time included)`, operation.sourceNode ?? proxied.node);
    }
    entryWords = Math.max(entryWords, words);
  }
  let recorded = 0n;
  game.operations.forEach((_, index) => { recorded |= 1n << BigInt(index); });
  for (const event of proxied.stateOnly) {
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

  const fields = game.fields.length;
  const targets = game.targets.length;
  const fixed = headerWords + 2 * (fields + targets + slotOverhead);
  const entry = Math.min(entryWords, cardLimits.payloadWords) + entryOverhead;
  const ring = Math.max(0, Math.min(cardLimits.ring, Math.floor((cardLimits.pages - fixed) / entry)));
  if (fixed > cardLimits.pages) {
    problem(`Proxied class ${name} needs ${fixed} card pages for its header and two state slots of ${fields + targets} ` +
      `fields; a card has ${cardLimits.pages} (pages ${cardLimits.firstPage} to ${cardLimits.firstPage + cardLimits.pages - 1})`);
  } else if (recorded && ring < minimumRing) {
    problem(`Proxied class ${name} leaves room for ${ring} ring events of ${entry * 4} bytes; at least ${minimumRing} are needed ` +
      `between confirmations. Use fewer fields, fewer input words, or stateOnly events`);
  }
  if (problems.length) return { problems };
  return {
    layout: {
      hosts: proxied.hosts.reduce((mask, host) => mask | 1 << host, 0) >>> 0,
      firstPage: cardLimits.firstPage, pages: cardLimits.pages, ring: recorded ? ring : 0,
      fields, targets, entryWords, recorded,
    },
    problems,
  };
}
