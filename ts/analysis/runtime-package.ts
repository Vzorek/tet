/** Existing TET package envelope, v3: execution kind follows root requirement. */
export interface RuntimePackage {
  name: string;
  revision: number;
  hardware: string;
  pausedEvents?: "keep" | "discard";
  requiredRoot: "mini" | "full";
  classes: readonly { name: string; code: string }[];
}

export function encodeRuntimePackage(game: RuntimePackage): Uint8Array {
  const chunks: Buffer[] = [];
  function integer(value: number, bytes: 1 | 2 | 4): void {
    if (!Number.isInteger(value) || value < 0 || value >= 2 ** (8 * bytes)) throw Error("Package integer overflow");
    const buffer = Buffer.alloc(bytes);
    buffer.writeUIntLE(value, 0, bytes);
    chunks.push(buffer);
  }
  function string(value: string, width: 2 | 4): void {
    const bytes = Buffer.from(value, "utf8");
    integer(bytes.length, width);
    chunks.push(bytes);
  }
  integer(71, 1); integer(3, 1);
  string(game.name, 2); integer(game.revision, 4);
  integer(game.pausedEvents === "discard" ? 1 : 0, 1); // Pause gates local input; partitioned events remain valid.
  integer(game.requiredRoot === "full" ? 1 : 0, 1);
  integer(1, 1); // Runtime Bayou JS, never the legacy monotonic modification protocol.
  string("", 4); // Native schema registration lives in executable JS.
  integer(game.classes.length, 2);
  for (const device of game.classes) { string(device.name, 2); integer(0, 2); }
  integer(game.classes.length, 2);
  for (const device of game.classes) {
    string(device.name, 2); string(game.hardware, 2); string(device.code, 4);
  }
  const result = Buffer.concat(chunks);
  if (result.length > 65536) throw Error("Game exceeds the existing 64 KiB cache object limit");
  return result;
}
