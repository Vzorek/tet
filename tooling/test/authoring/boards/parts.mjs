import assert from "node:assert/strict";
import { cp, rm, writeFile } from "node:fs/promises";
import { join } from "node:path";
import { journey, until } from "../journey.mjs";
import { Bench, Missing, benches, cut, fields, map } from "./bench.mjs";
import { ports } from "./ports.mjs";

export { assert, cut, fields, until };

/**
 * One part of the run on boards as a journey: `play(j, bench)` with a Bench of its own, given back at the end however it ends (`skip`: see there). A part whose
 * boards are not there is said to be skipped, and does not fail. The next run of a part replaces its pictures: those of one that failed are kept beside them, as
 * `<name>-failed-<UTC time>`.
 */
export async function part(name, title, play, skip = 0) {
  const bench = new Bench(join(process.env.TET_BOARDS_CONSOLES ?? join(process.env.TET_REVIEW ?? "build/authoring", "consoles"), name), process.env.TET_BOARDS_FIRMWARE, `Tet: ${title}`, skip);
  const stop = (signal) => bench.release().finally(() => process.exit(signal === "SIGINT" ? 130 : 143));
  for (const signal of ["SIGINT", "SIGTERM"]) process.once(signal, stop);
  let missing = null, failed = false;

  try {
    await journey(name, title, async (j) => {
      // An error of the page that only says that the root is away for a moment, which some steps make it.
      j.allowed.push(/503 \(Service Unavailable\).*\/api\/(root|host)$/, /409 \(Conflict\).*\/api\/root$/);
      try {
        await play(j, bench);
      } catch (error) {
        if (!(error instanceof Missing)) {
          failed = true;
          throw error;
        }
        missing = error.message;
      }
    });
  } finally {
    await bench.release();
  }

  if (failed) {
    const review = join(process.env.TET_REVIEW ?? "build/authoring", name), kept = `${review}-failed-${new Date().toISOString().slice(0, 19).replaceAll(":", "-")}`;
    await cp(review, kept, { recursive: true });
    console.log(`${name}: what was seen of the failure is kept in ${join(kept, "review.html")}`);
  }

  if (missing) console.log(`${name}: SKIPPED, ${missing}`);
  else for (const { type, why } of bench.skipped) console.log(`${name}: played without a ${type}: ${why}`);
}

/** The first step of a part: what the bench has, and the boards claimed, checked and flashed. */
export async function claimed(j, bench, wanted, optional = []) {
  await j.step("The boards", {
    goal: `Use these boards and no others: ${[...wanted, ...optional.map((type) => `${type} if there is one`)].join(", ")}.`,
    expect: "Each board is what its bench says, runs the bench's firmware at low power, and answers on its console.",
  }, async ({ text }) => {
    const plugged = await map();
    if (plugged) text("What is plugged in now", (await ports()).map((port) => `${port.socket}  ${port.what}  ${port.serial || "no serial"}  ${port.ids.join(" ")}`).join("\n"));
    const there = await benches().catch((error) => { if (plugged) return []; throw error; });
    text("What the bench has now", there.map(({ name, state, tags, text }) => `${name}  ${state}\n    ${tags.join(" ")}\n    ${text}`).join("\n"));
    try {
      await bench.claim(wanted, optional);
    } finally {
      text("The boards used, and what speaks for each", [...bench.boards.map((board) => `${board.name}: ${JSON.stringify(board.found)}${board.save ? ", its flash is kept first" : ""}`),
        ...bench.skipped.map(({ type, why }) => `no ${type}: ${why}`)].join("\n"));
    }
    await bench.flashAll();
    await bench.quieten();
    await bench.forget();
    text("Their first words", bench.boards.map((board) => `${board.name}${board.saved ? ` (what was on it: ${board.saved})` : ""}\n${board.lines.filter((line) => /^TET (READY|STATUS)/.test(line)).join("\n")}`).join("\n\n"));
  });
  return bench.boards;
}

/** What each board's console says, for the review: the last `lines` of each. */
export const consoles = (boards, lines = 12) => boards.map((board) => `== ${board.name} ${board.mac}\n${board.lines.slice(-lines).join("\n")}`).join("\n\n");

/** The end of a part: no board failed, and each has memory left. */
export async function healthy(j, bench, { heap = 20_000, block = 12_000 } = {}) {
  await j.step("Every board is well", {
    goal: "Know that nothing went wrong on a board that the page did not say.",
    expect: "No failure in any console, all at low power, and memory left.",
  }, async ({ text }) => {
    const said = [];
    for (const board of bench.boards) {
      const status = await board.status();
      said.push(`${board.name}: heap ${status.heap}, least ${status.minheap}, largest block ${status.block}, stack ${status.stack}, loop ${status.loop_us} us, radio ${status.radio} dBm, failures ${status.failures}, dropped ${status.dropped}, error ${status.error}`);
      assert.deepEqual(board.faults, [], board.name);
      assert.equal(status.error, "none", board.name);
      assert.equal(status.failures, "0", `${board.name}: its failure log`);
      assert.ok(Number(status.minheap) >= heap && Number(status.block) >= block, `${board.name}: ${said.at(-1)}`);
    }
    text("What each says of itself", said.join("\n"));
    text("The last lines of each console", consoles(bench.boards, 25));
  });
}

/** The game of game/, as an author's project, with `setup` as its setup file. */
export async function project(j, setup, game = join(import.meta.dirname, "game")) {
  const made = j.tet("init", "my-game");
  assert.equal(made.status, 0, made.stderr);
  for (const file of ["setup.ts", "expectations.json"]) await rm(join(j.folder, file), { force: true });
  await cp(game, j.folder, { recursive: true });
  await writeFile(join(j.folder, "setup.ts"), setup);
  const built = j.tet("build", "my-game");
  assert.equal(built.status, 0, built.stdout + built.stderr);
  return built;
}

/** What each button of a type does in the game of game/, by the name it has on the board: the number it knocks with, or "cut". */
export const buttons = {
  semaphore: [["SW1", "sw1_clicked", "cut"], ["SW2", "sw2_clicked", 1]],
  rg_box: [["the left button on its screen", "primary", "cut"], ["the middle button on its screen", "secondary", 1], ["the right button on its screen", "back", 2]],
  robodeck: [["UP of the D-pad", "up_clicked", "cut"], ["DOWN", "down_clicked", 1], ["LEFT", "left_clicked", 2], ["RIGHT", "right_clicked", 3], ["BOOT", "boot", 4]],
};
buttons["logic-v2.0"] = buttons["logic-v2.1"] = [["the middle of the right cross", "right_enter_clicked", "cut"],
  ...["left_up", "left_down", "left_left", "left_right", "left_enter", "right_up", "right_down", "right_left", "right_right"].map((name, i) => [name.replace("_", " cross, ").replace("enter", "the middle"), `${name}_clicked`, i + 1])];

/** What a person sees and hears of the game of game/, by type. */
export const looks = {
  semaphore: "one more LED is lit, orange, for each cut",
  rg_box: "the screen says Wood, the pile and the cuts, can be read and is not mirrored; it beeps at the cut",
  robodeck: "a green bar on top of the panel, one orange block for each cut, upright, with no flicker",
  "logic-v2.0": "one more orange LED in the 10x10 for each cut, from the top left, and the 5 LEDs on top green; it beeps at the cut",
  "logic-v2.1": "one more orange LED in the 10x10 for each cut, from the top left, and the 5 LEDs on top green; it beeps at the cut",
};

/**
 * Asks a person for what no program can do or see, and goes on as soon as `done` holds; what is not done in `ms` is said and left out. $TET_BOARDS_HANDS is 1 with a
 * person at the bench, and `simulated` in the dry run, whose `simulate` does it. Without it, nobody is asked.
 */
export const hands = process.env.TET_BOARDS_HANDS ?? "";
export async function person(what, done, simulate, ms = 60_000) {
  console.log(`\n>>> PLEASE: ${what}`);
  if (hands === "simulated") await simulate();
  const seen = await until(done, what, ms).then(() => true, () => false);
  console.log(seen ? ">>> Thank you, seen." : ">>> Not seen: going on without it.");
  return `${seen ? "seen" : "NOT SEEN"}: ${what}`;
}

/** The frame of the admin page in the app, or the page itself. */
export class Organizer {
  constructor(page, frame = page) {
    Object.assign(this, { page, frame });
  }

  ask(text) { return this.frame.locator(".ask[role=alertdialog]").filter({ hasText: text }); }

  /** Agrees to the question that a press asks: `button` is its own word for yes. */
  async agree(question, button) {
    const asked = this.ask(question);
    await asked.waitFor();
    const said = (await asked.innerText()).trim();
    await asked.getByRole("button", { name: button, exact: true }).click();
    return said;
  }

  /** Goes to Play, on the admin page alone. */
  async toPlay() {
    await this.frame.locator("#switch").getByText("Play").click();
    await this.frame.locator("body:not(.setting)").waitFor();
  }

  tool(name) { return this.frame.locator(`#tool-${name}`); }
  running() { return this.frame.locator("#bar.running").waitFor(); }
  paused() { return this.frame.locator("#bar.paused").waitFor(); }

  /** The panel on the right, which holds the schedule and the values. */
  async panel() {
    const panel = this.frame.locator("#panel");
    if (!(await panel.isVisible())) await this.frame.locator("#toggle-panel").click();
    await panel.waitFor();
  }

  /** The field of a value of the game: one the organizer changes, or one all share. */
  value(name) { return this.frame.locator("#param-list form").filter({ has: this.frame.locator("strong", { hasText: new RegExp(`^${name}$`) }) }); }

  async shown(name) { return Number(await this.value(name).locator("input").inputValue()); }

  async set(name, value) {
    const form = this.value(name);
    await form.locator("input").fill(String(value));
    await form.getByRole("button").click();
    await this.frame.locator("#notice", { hasText: `→ ${value}` }).waitFor();
  }

  /** Opens the box of a device by its row in the list, and reads its state as the page shows it. */
  async box(mac) {
    const box = this.frame.locator("#boxes .box");
    await this.frame.locator(`[data-at="pick ${mac}"]`).click();
    await box.last().waitFor();
  }

  async states() {
    const out = [];
    for (const pre of await this.frame.locator("#boxes .box pre:first-of-type").allInnerTexts()) if (pre.trim().startsWith("{")) out.push(JSON.parse(pre));
    return out;
  }
}
