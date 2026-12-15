/**
 * Which board is which, before anything is erased (devices/README.md#from-the-browser). Several of Tet's boards have the
 * same chip, some even the same module, so a claim by its tags alone, or the chip alone, can hand out the wrong one. What a
 * bench says of itself, what the chip answers and what is on its flash must agree; where they do not say enough, a person
 * says which board it is (`run.mjs confirm`). Nothing here talks to a board: text and bytes in, a verdict out.
 */

/** What each type's board is: its chip, the flash (MB) its firmware needs, and PSRAM if it does, and which USB its `console` is at, the chip's own or a bridge at its UART; `says` finds it in a bench's own words. */
export const types = {
  semaphore: { chip: "esp32c3", console: "usb", flash: 4, says: /\bsemaphore|\bsemi-?semafor/i },
  "s3-root": { chip: "esp32s3", console: "uart", flash: 16, psram: 8, says: /\bs3-root\b/i, plain: /devkitc?.*n16r8|n16r8.*devkit/i },
  rg_box: { chip: "esp32", console: "uart", flash: 4, says: /\brg[ _-]?box|\brouting[ -](system|game|box)/i },
  "logic-v2.0": { chip: "esp32s3", console: "uart", flash: 4, says: /\blogic\b[ _-]*v?2\.0\b/i },
  "logic-v2.1": { chip: "esp32s3", console: "uart", flash: 4, says: /\blogic\b[ _-]*v?2\.1\b/i },
  robodeck: { chip: "esp32s3", console: "uart", flash: 4, says: /\brobo-?deck|\bsaturn\b/i },
};

/** A Logic without its version: not a logic level, analyzer or probe. */
const someLogic = /\blogic\b(?!([- ]level|[- ]analy|[- ]probe))/i;

/** `benchd benches`, as it prints them: `{ name, free, state, tags, text }`. */
export function parseBenches(output) {
  const out = [];

  for (const line of output.split("\n")) {
    const head = /^(\S+)\s+(.*\S)\s*$/.exec(line), more = line.trim();

    if (head) out.push({ name: head[1], state: head[2], free: head[2] === "free", tags: [], text: "" });
    else if (!more || !out.length) continue;
    else if (more.split(/\s+/).every((word) => /^[\w-]+=\S+$/.test(word))) out.at(-1).tags.push(...more.split(/\s+/));
    else if (!/^group:/.test(more)) out.at(-1).text += (out.at(-1).text ? " " : "") + more;
  }

  return out;
}

/**
 * The types that these words of a bench name: none, one, or, for a Logic without its version, both of its versions. A bare
 * ESP32-C3 board counts as a semaphore, and an N16R8 DevKit as an s3-root: their firmware runs on those.
 */
export function named(bench, notes = "") {
  const words = `${bench.tags.join(" ")} ${bench.text} ${notes}`, chip = bench.tags.find((tag) => tag.startsWith("soc="))?.slice(4);
  const found = Object.keys(types).filter((type) => types[type].says.test(words));

  if (!found.some((type) => type.startsWith("logic")) && someLogic.test(words)) found.push("logic-v2.0", "logic-v2.1");
  if (found.length) return found;
  if (chip === "esp32c3" && /esp32-?c3 board/i.test(bench.text)) return ["semaphore"];
  if (chip === "esp32s3" && types["s3-root"].plain.test(words)) return ["s3-root"];
  return [];
}

/** The benches that may be a board of `type`, and what speaks against the others of its chip. */
export function candidates(benches, type) {
  return benches.filter((bench) => bench.tags.includes(`soc=${types[type].chip}`) && named(bench).includes(type));
}

/**
 * The fewest tags that no other board fits, so that a claim can only give a board of `type`: `{ tags }`, or `{ why }` if there is none, they are
 * all in use, or its tags do not set it apart.
 */
export function claimTags(benches, type) {
  const mine = candidates(benches, type), free = mine.filter((bench) => bench.free);

  if (!mine.length) return { why: `no bench says it is a ${type}` };
  if (!free.length) return { why: `every ${type} is in use: ${mine.map((bench) => `${bench.name} ${bench.state}`).join(", ")}`, busy: true };

  const soc = `soc=${types[type].chip}`, fits = (tags) => benches.filter((bench) => tags.every((tag) => bench.tags.includes(tag)));
  const apart = (tags) => fits(tags).every((bench) => mine.includes(bench));

  if (apart([soc])) return { tags: [soc], count: free.length };

  for (const bench of free) {
    const rest = bench.tags.filter((tag) => tag !== soc);

    for (const tag of rest) if (apart([soc, tag])) return { tags: [soc, tag], count: fits([soc, tag]).filter((b) => b.free).length };
    for (const a of rest) for (const b of rest) if (a < b && apart([soc, a, b])) return { tags: [soc, a, b], count: fits([soc, a, b]).filter((x) => x.free).length };
  }

  return { why: `the tags of ${free.map((bench) => bench.name).join(", ")} fit other boards too, so a claim could give one of those: give the bench a tag of its own` };
}

/** What `esptool flash-id` says: `{ chip, flash, psram, mac }`, sizes in MB. */
export function parseChip(output) {
  const chip = /^(?:Chip type:|Chip is|Detecting chip type\.*)\s*(ESP32(?:-[A-Z]\d+)?)/im.exec(output)?.[1] ?? /^Connected to (ESP32(?:-[A-Z]\d+)?)/m.exec(output)?.[1];
  const size = (found) => (found ? Number(found[1]) * (found[2] === "KB" ? 1 / 1024 : 1) : null);
  return {
    chip: chip?.toLowerCase().replace("-", "").replace(/^esp32(pico|d0|u4|s0).*/, "esp32") ?? null,
    flash: size(/^Detected flash size:\s*(\d+)(MB|KB)/m.exec(output)),
    psram: size(/Embedded PSRAM (\d+)(MB)/.exec(output)) ?? 0,
    mac: /^MAC:\s*([0-9a-f:]{17})/im.exec(output)?.[1].replaceAll(":", "").toLowerCase() ?? null,
  };
}

/** The app partitions of a partition table as it is on the flash: `[{ label, offset, size }]`. */
export function appPartitions(table) {
  const out = [];

  for (let at = 0; at + 32 <= table.length && table.readUInt16LE(at) === 0x50aa; at += 32)
    if (table[at + 2] === 0) out.push({ offset: table.readUInt32LE(at + 4), size: table.readUInt32LE(at + 8), label: table.toString("latin1", at + 12, at + 28).replace(/\0.*/s, "") });

  return out;
}

const chipIds = { 0: "esp32", 5: "esp32c3", 9: "esp32s3" };

/** What an ESP-IDF image says of itself in its first 256 bytes: `{ project, version, chip }`, or null for anything else. */
export function imageIdentity(bytes) {
  if (bytes.length < 0x90 || bytes[0] !== 0xe9 || bytes.readUInt32LE(0x20) !== 0xabcd5432) return null;
  const text = (at, length) => bytes.toString("latin1", at, at + length).replace(/\0.*/s, "");
  return { project: text(0x50, 32), version: text(0x30, 32), chip: chipIds[bytes.readUInt16LE(12)] ?? null };
}

/**
 * Whether a claimed board may be erased as a `type`. `found` is what was read: `{ bench, notes, chip, projects, status, known }`, `bench` and
 * `notes` the bench's own words, `chip` of `parseChip`, `projects` the project names of the images on it, `status` the fields of its
 * `TET STATUS` if it answered, `mapped` `{ mac }` of a map that says that it is one (ports.mjs), in place of a bench, and `known` the type a person confirmed for its MAC. Gives `{ ok, save, why }`: `save`, that it runs something other than Tet, so its flash is
 * to be kept first; `why`, what speaks against it, or what is not known.
 */
export function judge(type, { bench, notes = "", chip, projects = [], status = null, known = null, mapped = null }) {
  const want = types[type], why = [], says = named(bench, notes), tet = projects.filter((project) => project in types);
  const save = !projects.length || projects.some((project) => !(project in types));

  if (!chip?.chip || !chip.mac) why.push("the chip did not say what it is");
  else if (chip.chip !== want.chip) why.push(`its chip is ${chip.chip}, a ${type} has ${want.chip}`);
  else {
    if ((chip.flash ?? 0) < want.flash) why.push(`it has ${chip.flash ?? "unknown"} MB of flash, the firmware needs ${want.flash}`);
    if (chip.psram < (want.psram ?? 0)) why.push(`it has ${chip.psram} MB of PSRAM, the firmware needs ${want.psram}`);
  }

  if (mapped && chip?.mac && mapped.mac !== chip.mac)
    why.push(mapped.mac ? `its MAC is ${chip.mac}, the map says ${mapped.mac}` : `its MAC is ${chip.mac}: if it is the ${type}, put that into the map`);

  if (known && known !== type) why.push(`a person said that this board is a ${known}`);

  if (known !== type) {
    if (mapped) ; // The map says what it is.
    else if (!says.includes(type)) why.push(says.length ? `its bench says it is a ${says.join(" or ")}` : "its bench does not say what it is");
    else if (says.length > 1) why.push(`its bench says it may be a ${says.join(" or a ")}: read which on the board`);

    for (const project of tet) if (project !== type) why.push(`it runs the firmware of a ${project}`);

    if (status?.capability === "full" && type !== "s3-root") why.push("its console says it can be a full root, as only an s3-root can");
  }

  return { ok: !why.length, save, why };
}
