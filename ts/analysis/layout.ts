import type { Container, Field, NativeGame, Target } from "./native-model.js";
import { deviceLimits } from "./device-limits.js";
import { messageLayouts, ownComponents, targetSlots } from "./runtime-game.js";

/**
 * A class's state as bytes (tet/docs/state-layout.md): each value has a fixed width, implied by its declared range,
 * and an offset in the class's packed state, in which devices keep it. The package carries widths
 * and offsets, and a device checks them against the budget when it loads a class.
 */
export type Width = 1 | 2 | 4 | 6;

/** The width of a device id (tet/docs/state-layout.md#device-ids-as-values). */
export const idWidth = 6;

/** The largest device id, 48 bits. */
export const maxId = 2 ** 48 - 1;

export interface LayoutEntry {
  name: string;
  /** A declared scalar field, a hidden scalar field (a due time), a container, an own monotonic component or a hidden value. */
  kind: "field" | "hidden" | "container" | "component";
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

/** A value's width by its declared maximum: a number's, or six bytes for a device id (any maximum past u32). */
export function valueWidth(max: number): Width {
  return max > 0xffff_ffff ? idWidth : numberWidth(max);
}

/** A scalar field's width: a Flag 1 B, a device id 6 B, a number by its range. */
export function fieldWidth(field: Field): Width {
  return field.codecKind === "device" ? idWidth : field.codecKind === "flag" ? 1 : numberWidth(field.max);
}

/** One slot of a monotonic field: a Flag 1 B, a Max by its range, a counter's component u32. */
export function targetWidth(target: Target): 1 | 2 | 4 {
  return target.kind === "flag" ? 1 : target.kind === "max" ? numberWidth(target.max) : 4;
}

/** A container's bytes: its elements' bits, packed, the last byte padded with ones (tet/docs/state-layout.md#containers). */
export function containerBytes(container: Container): number {
  return Math.ceil(container.capacity * container.bits / 8);
}

/**
 * The layout of `game`'s state, in package order: its scalar fields in declaration order (the due times of scheduled
 * events, hidden, after them), its containers, then under a partial root the device's own monotonic components (a KeyedCounter one
 * u32 a slot); under a full root a class that reacts to timeline events keeps the timeline number its history holds
 * last, a hidden u16. Packed, no padding.
 */
export function layoutOf(game: NativeGame, partial: boolean): Layout {
  const entries: LayoutEntry[] = [];
  let offset = 0;
  const add = (name: string, kind: LayoutEntry["kind"], width: number) => {
    entries.push({ name, kind, width, offset });
    offset += width;
  };
  for (const field of game.fields) {
    add(field.name, field.name.endsWith("__due") ? "hidden" : "field", fieldWidth(field));
  }
  for (const container of game.containers ?? []) add(container.name, "container", containerBytes(container));
  if (partial) {
    for (const index of ownComponents(game)) {
      const target = game.targets[index];
      add(target.name, "component", targetWidth(target) * targetSlots(target));
    }
  } else if (messageLayouts(game, []).length) {
    add("timeline", "hidden", 2);
  }
  return { entries, bytes: offset };
}

/** The build's printout of a class's layout: one line a value, its offset and width in bytes. */
export function formatLayout(name: string, layout: Layout): string {
  return [`class ${name}: ${layout.bytes} of ${deviceLimits.stateBytes} B`,
    ...layout.entries.map(item => `  ${String(item.offset).padStart(3)} ${String(item.width).padStart(2)} B ${item.name}${
      item.kind === "field" ? "" : ` (${item.kind})`}`)].join("\n");
}
