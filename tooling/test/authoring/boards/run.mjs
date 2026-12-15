/**
 * The run of Tet on real boards, part by part (devices/README.md#from-the-browser):
 *
 *     node run.mjs benches | ports | flash <type>... | confirm <mac> <type> | <part>...
 *
 * Without arguments, the parts in $TET_BOARDS_PARTS, or all. Each part claims its own boards, after looking at what the bench has then, and gives them back.
 */
import { spawn } from "node:child_process";
import { join } from "node:path";
import { Bench, benches, confirm, known, map } from "./bench.mjs";
import { consoleOf } from "./esptool.mjs";
import { claimTags, named, types } from "./identify.mjs";
import { findPort, openers, ports } from "./ports.mjs";

export const parts = ["first-boot", "full", "partial", "offline"];
const [first, ...rest] = process.argv.length > 2 ? process.argv.slice(2) : (process.env.TET_BOARDS_PARTS ?? parts.join(" ")).split(" ");

if (first === "confirm") {
  await confirm(...rest);
  console.log(await known());
} else if (first === "ports") {
  // Reads only what the system knows of them: opens none.
  const there = await ports(), said = await map();
  for (const port of there) {
    const open = await openers(port.path).catch(() => []);
    console.log(`socket ${port.socket}  ${port.native ? `serial ${port.serial}` : `bridge, ${port.serial ? `serial ${port.serial}` : "no serial"}`}  ${port.what}  now ${port.name}${open.length ? `, open in ${open.join(", ")}` : ""}${port.ids.map((id) => `\n    ${id}`).join("")}`);
  }
  for (const [type, boards] of Object.entries(said?.boards ?? {}))
    for (const board of boards) {
      const { port, why } = findPort(there, board, type, said.never, process.env.TET_BOARDS_FIRMWARE && await consoleOf(join(process.env.TET_BOARDS_FIRMWARE, type)) || undefined);
      console.log(`${type}: ${port ? `${port.name} now, MAC ${board.mac ?? "not in the map: it will be read, and the board refused"}` : why}`);
    }
} else if (first === "flash") {
  // The bench's firmware onto one board of each type given, a type twice for two, one after another, each checked first as in a part.
  const bench = new Bench(join(process.env.TET_REVIEW ?? "build/authoring", "consoles/flash"), process.env.TET_BOARDS_FIRMWARE, "Tet: firmware");
  for (const signal of ["SIGINT", "SIGTERM"]) process.once(signal, () => bench.release().finally(() => process.exit(1)));
  try {
    for (const type of rest) {
      const at = bench.boards.length;
      await bench.claim([type]);
      const status = await bench.flash(bench.boards[at]);
      console.log(`${type} ${status.mac}: ${JSON.stringify(status)}`);
    }
  } finally {
    await bench.release();
  }
} else if (first === "benches") {
  const there = await benches();
  for (const bench of there) console.log(`${bench.name}: ${bench.state}, ${named(bench).join(" or ") || "not a board of Tet's, or it does not say"}`);
  for (const type of Object.keys(types)) {
    const { tags, why } = claimTags(there, type);
    console.log(`${type}: ${tags ? `claimed by ${tags.join(" ")}` : why}`);
  }
} else {
  const wanted = [first, ...rest], odd = wanted.filter((part) => !parts.includes(part));
  if (odd.length) throw Error(`no part ${odd.join(", ")}: they are ${parts.join(", ")}`);
  for (const part of wanted) {
    const child = spawn(process.execPath, [join(import.meta.dirname, `${part}.mjs`)], { stdio: "inherit" });
    // Only the part is stopped: it gives its boards back first.
    const pass = (signal) => child.kill(signal);
    for (const signal of ["SIGINT", "SIGTERM"]) process.on(signal, pass);
    const code = await new Promise((done) => child.on("exit", done));
    for (const signal of ["SIGINT", "SIGTERM"]) process.off(signal, pass);
    if (code) { process.exitCode = 1; if (code === 130 || code === 143) break; }
  }
}
