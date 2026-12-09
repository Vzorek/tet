// TextEncoder and plain byte loops, not Node's Buffer: Studio's browser compiler runs this module too.
const utf8 = new TextEncoder();

/** A string's length in UTF-8 bytes. */
export function utf8Length(value: string): number {
  return utf8.encode(value).length;
}

/** Orders two strings by their UTF-8 bytes, as the firmware's tables are ordered. */
export function compareUtf8(a: string, b: string): number {
  const left = utf8.encode(a), right = utf8.encode(b);
  for (let i = 0; i < Math.min(left.length, right.length); ++i) {
    if (left[i] !== right[i]) return left[i] - right[i];
  }
  return left.length - right.length;
}

/** 32-bit FNV-1a over UTF-8 bytes (or raw bytes). */
export function fnv1a32(input: string | Uint8Array): number {
  const bytes = typeof input === "string" ? utf8.encode(input) : input;
  let hash = 0x811c9dc5;
  for (const byte of bytes) hash = Math.imul(hash ^ byte, 0x01000193) >>> 0;
  return hash;
}

/** Hash used for setup keys; tests inject a weaker one to force collisions. */
export type SetupKeyHash = (text: string) => number;

/**
 * Stable setup row key for a bundle name. The high bit keeps stable keys
 * disjoint from the old positional keys 1..K, so an old row never matches.
 */
export function stableSetupKey(name: string, hash: SetupKeyHash = fnv1a32): number {
  return (hash(`tet.setup:${name}`) | 0x8000_0000) >>> 0;
}
