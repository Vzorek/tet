import type { Field, NativeGame, Target } from "./native-model.js";
import { deviceLimits } from "./device-limits.js";
import { messageLayouts, ownComponents, targetSlots } from "./runtime-game.js";

/**
 * A class's state as bytes (tet/docs/state-layout.md): each value has a fixed width, implied by its declared range,
 * and an offset in the class's packed state. Devices still keep one word a value until stage
 * L2; the package carries widths and offsets, and a device checks them against the budget when it loads a class.
 */
export type Width = 1 | 2 | 4 | 6;

/** The width of a device id (tet/docs/state-layout.md#device-ids-as-values). */
export const idWidth = 6;

/** The largest device id, 48 bits. */
export const maxId = 2 ** 48 - 1;

export interface LayoutEntry {
  name: string;
  /** A declared scalar field, a hidden scalar field (a due time), an own monotonic component or a hidden value. */
  kind: "field" | "hidden" | "component";
  type: "bool" | "u8" | "u16" | "u32" | "id";
  width: number;
  offset: number;
}

export interface Layout {
  entries: LayoutEntry[];
  bytes: number;
}

/** A number's width: the narrowest of u8, u16 and u32 that holds its declared maximum. */
export function numberWidth(max: number | undefined): 1 | 2 | 4 {
  return max === undefined ? 4 : max <= 0xff ? 1 : max <= 0xffff ? 2 : 4;
}

/** A scalar field's width: a Flag 1 B, a device id 6 B, a number by its range. */
export function fieldWidth(field: Field): Width {
  return field.codecKind === "device" ? idWidth : field.codecKind === "flag" ? 1 : numberWidth(field.max);
}

/** One slot of a monotonic field: a Flag 1 B, a Max by its range, a counter's component u32. */
export function targetWidth(target: Target): 1 | 2 | 4 {
  return target.kind === "flag" ? 1 : target.kind === "max" ? numberWidth(target.max) : 4;
}

function typeOf(width: number, flag: boolean): LayoutEntry["type"] {
  return flag ? "bool" : width === 1 ? "u8" : width === 2 ? "u16" : width === idWidth ? "id" : "u32";
}

/**
 * The layout of `game`'s state, in package order: its scalar fields in declaration order (the due times of scheduled
 * events, hidden, after them), then under a partial root the device's own monotonic components (a KeyedCounter one
 * u32 a slot); under a full root a class that reacts to timeline events keeps the timeline number its history holds
 * last, a hidden u16. Packed, no padding.
 */
export function layoutOf(game: NativeGame, partial: boolean): Layout {
  const entries: LayoutEntry[] = [];
  let offset = 0;
  const add = (name: string, kind: LayoutEntry["kind"], width: number, flag: boolean) => {
    entries.push({ name, kind, type: typeOf(width, flag), width, offset });
    offset += width;
  };
  for (const field of game.fields) {
    add(field.name, field.name.endsWith("__due") ? "hidden" : "field", fieldWidth(field), field.codecKind === "flag");
  }
  if (partial) {
    for (const index of ownComponents(game)) {
      const target = game.targets[index];
      add(target.name, "component", targetWidth(target) * targetSlots(target), target.kind === "flag");
    }
  } else if (messageLayouts(game, []).length) {
    add("timeline", "hidden", 2, false);
  }
  return { entries, bytes: offset };
}

/** The build's printout of a class's layout: one line a value. */
export function formatLayout(name: string, layout: Layout): string {
  return [`class ${name}: ${layout.bytes} of ${deviceLimits.stateBytes} B`,
    ...layout.entries.map(item => `  ${String(item.offset).padStart(3)} ${item.type.padEnd(4)} ${item.name}${
      item.kind === "field" ? "" : ` (${item.kind})`}`)].join("\n");
}
