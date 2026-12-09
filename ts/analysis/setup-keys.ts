/** 32-bit FNV-1a over UTF-8 bytes (or raw bytes). */
export function fnv1a32(input: string | Uint8Array): number {
  const bytes = typeof input === "string" ? new TextEncoder().encode(input) : input;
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
