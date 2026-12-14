import assert from "node:assert/strict";
import { cp, mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { adapterGame } from "../analysis/adapter-core.js";
import { withDeviceEvents } from "../analysis/device-events-cli.js";
import { deviceEvents, deviceEventsDeclaration } from "../analysis/device-types.js";
import { buildGame } from "../analysis/game-build.js";
import { formatDiagnostic } from "../analysis/project.js";

// Hardware events with parameters (docs/screens.md#buttons): a device type declares them, a handler gets them after
// `now`, and passes them on into a game's input; games/chords plays a Logic chord's `buttons`.
const tet = fileURLToPath(new URL("../../../", import.meta.url));
const authoring = join(tet, "ts/games/authoring.d.ts");
const games = join(tet, "ts/games");

/** games/chords built from a copy with `change` made to `file`: the build's errors, and the Logic adapter's code. */
async function build(file = "", change: (text: string) => string = text => text) {
  // Beside the games, so that its imports and tsconfig.json lead where theirs do.
  const project = await mkdtemp(join(games, ".chords-"));
  try {
    await cp(join(games, "chords"), project, { recursive: true });
    if (file) await writeFile(join(project, file), change(await readFile(join(project, file), "utf8")));
    const out = join(project, ".out");
    const result = await buildGame(join(project, "tsconfig.json"), out);
    const errors = result.diagnostics.filter(item => item.category === 1).map(item => formatDiagnostic(item));
    const logic = errors.length ? "" : await readFile(join(out, "adapter-player-logic-v2.0.js"), "utf8");
    return { errors, logic };
  } finally { await rm(project, { recursive: true, force: true }); }
}

test("authoring.d.ts declares every device type's events with their parameters, as device-types.ts has them", async () => {
  const text = await readFile(authoring, "utf8");
  assert.equal(text, withDeviceEvents(text, deviceEventsDeclaration()), "run npm run declare:devices");
  assert.match(text, /readonly left_chord: \{ readonly buttons: number; \};/);
  assert.match(text, /readonly "logic": DeviceEvents0;/);
  assert.deepEqual(deviceEvents("s3-root"), { tap: {}, light: {} });
  assert.deepEqual(deviceEvents("semaphore")?.chord, { buttons: "u8" });
  assert.match(text, /readonly chord: \{ readonly buttons: number; \};/);
  assert.equal(deviceEvents("generic"), undefined, "any device: checked nowhere");
});

test("a Logic chord's buttons reach its handler, which passes them on into the game's input", async () => {
  const { errors, logic } = await build();
  assert.deepEqual(errors, []);
  let on: Record<string, (now: number, parameters?: object) => unknown> = {};
  const api = {
    game: (text: string) => adapterGame(text, { read: () => 0, gameTime: () => 0 }),
    adapter: (handlers: typeof on) => { on = handlers; },
    renderer: () => {},
  };
  new Function("__mjaculusModules", logic)({ "tet-bayou": api });
  // Event codes in the order of the class's events: chord 1, strum 2. Up and right: bits 0 and 3.
  assert.deepEqual(Array.from(on.left_chord(0, { buttons: 0b01001 }) as number[]), [1, 0b01001]);
  assert.deepEqual(Array.from(on.right_enter_clicked(0, {}) as number[]), [2]);
});

test("the build refuses a parameter that the hardware event lacks, typed or not", async () => {
  const typed = await build("player-logic.ts", text => text.replace("{ buttons }) => game.events.chord(buttons)",
    "{ mask }) => game.events.chord(mask)"));
  assert.match(typed.errors.join("\n"), /error TS2339: Property 'mask' does not exist on type '\{ readonly buttons: number; \}'/);

  const loose = await build("player-logic.ts", text => text.replace(`defineAdapter<typeof player, "logic">`, "defineAdapter<typeof player>")
    .replace("{ buttons }) => game.events.chord(buttons)", "{ mask }) => game.events.chord(mask)")
    .replace("right_enter_clicked: () =>", "right_enter_clicked: (_now, given) => given.buttons ? undefined :")
    // Untyped, its render has the API of every device type, the text.
    .replace("api.status.set(x, game.state.local.buttons.get() & (1 << x) ? 0x00ff00 : 0);", "api.text(String(x));"));
  assert.match(loose.errors.join("\n"), /Hardware event "left_chord" has no parameter "mask": it has buttons\./);
  assert.match(loose.errors.join("\n"), /Hardware event "right_enter_clicked" has no parameter "buttons": it has none\./);

  const named = await build("player-logic.ts", text => text.replace(`defineAdapter<typeof player, "logic">`, "defineAdapter<typeof player>")
    .replace("left_chord:", "left_chord_up_down:")
    .replace("api.status.set(x, game.state.local.buttons.get() & (1 << x) ? 0x00ff00 : 0);", "api.text(String(x));"));
  assert.match(named.errors.join("\n"), /this device type has no hardware event "left_chord_up_down"/,
    "a chord's buttons are no longer part of its name");
});

// A board ignores a call off it; the build refuses what it can tell (docs/screens.md#what-a-device-can-do).
test("the build refuses a literal coordinate off the board, and a sound the board lacks", async () => {
  const status = "api.status.set(x, game.state.local.buttons.get() & (1 << x) ? 0x00ff00 : 0);";
  const off = await build("player-logic.ts", text => text.replace(status, `${status} api.display.set(3, 10, 0); api.status.set(-1, 0);`));
  assert.match(off.errors.join("\n"), /display\.set: 10 is off the board, whose places are the whole numbers 0 to 9\./);
  assert.match(off.errors.join("\n"), /status\.set: -1 is off the board, whose places are the whole numbers 0 to 4\./);
  assert.equal(new Set(off.errors).size, 2, "the two, once for each board of the family");

  const computed = await build("player-logic.ts", text => text.replace(status, `${status} api.display.set(game.state.local.buttons.get(), 9, 0);`));
  assert.deepEqual(computed.errors, [], "a computed one is the simulator's warning");

  const sound = await build("player-logic.ts", text => text.replace(status, `${status} api.playSound("boom");`));
  assert.match(sound.errors.join("\n"), /Argument of type '"boom"' is not assignable to parameter of type 'BoardSound'/);
});
