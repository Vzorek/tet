// `tet test --explore` (docs/tet.md#tet-test-folder---explore): plays a game's scenario over many seeds, as Studio's simulated game
// (studio/simulator/game.js) plays it, with random inputs, movement, power cuts and devices that join and leave, and reports what
// went wrong, with the seed that reproduces it.
import { createHash } from "node:crypto";
import {
  SimulatedGame,
  buttonsOf,
  buttonsFor,
  compilePlayers,
  normalizeDiagnostic,
  scenarioValues,
  validateScenario,
} from "../dist/shared.mjs";

/**
 * Journal bytes by board (docs/storage.md): `device`, the device's own `tet_journal`, and `root`, the `tet_root_journal` it
 * keeps while it is the root, as each board's `devices/<board>/partitions.csv` sizes them.
 */
export const JOURNALS = {
  semaphore: { device: 0x90000, root: 0xd0000 },
  "logic-v2.0": { device: 0x90000, root: 0xd0000 },
  "logic-v2.1": { device: 0x90000, root: 0xd0000 },
  robodeck: { device: 0x90000, root: 0xd0000 },
  rg_box: { device: 0x90000, root: 0x90000 },
  "s3-root": { device: 0x100000, root: 0x9e0000 },
};
/** The journal of a root on a computer (`ComputerRoot::Config::journal_bytes`, docs/full-root.md#on-a-computer). */
export const COMPUTER_JOURNAL_BYTES = 32 * 1024 * 1024;

/**
 * The journal that a device of `deviceType` has, against which its bytes an hour are measured, as GAME1025 measures a tick's:
 * the root's, if it is the `root` of a game with a `requiredRoot` of "partial" or "full", else the device's own. A full root
 * runs alone only on an `s3-root`, so on another board it runs on a computer, with that board as its gateway. A device type that
 * is no board, as `generic` or one a game names, may be any board that can be it: it has the smallest journal of them.
 */
export function journalBytes(deviceType, { root = false, requiredRoot = "partial" } = {}) {
  const board = JOURNALS[deviceType];
  if (!root) return board ? board.device : Math.min(...Object.values(JOURNALS).map((b) => b.device));
  if (requiredRoot !== "full") return board ? board.root : Math.min(...Object.values(JOURNALS).map((b) => b.root));
  if (deviceType === "s3-root" || !board) return Math.min(JOURNALS["s3-root"].root, COMPUTER_JOURNAL_BYTES);
  return COMPUTER_JOURNAL_BYTES;
}
/** The hours a session lasts unless `definePackage` says `expectedHours`, as the build takes them. */
const DEFAULT_HOURS = 8;
/** Seconds a device's problem lasts before it is a finding: one after a boot passes sooner. */
export const LASTING = 30;

/** Random numbers from 0 to 1 (mulberry32), as the simulated players have theirs. */
function randomNumbers(seed) {
  let state = seed >>> 0;
  return () => {
    state = (state + 0x6d2b79f5) >>> 0;
    let t = Math.imul(state ^ (state >>> 15), state | 1);
    t ^= t + Math.imul(t ^ (t >>> 7), t | 61);
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

/** The rules and arms of the names table (docs/compiler.md), by class code and handler code: `{ class, rule }`. */
function rulesOf(names) {
  const classes = new Map(), rules = new Map();
  for (const line of names.split("\n")) {
    const [kind, index, code, ...rest] = line.split(" ");
    if (kind === "class") classes.set(index, code);
    if (kind === "event") rules.set(`${Number(index) + 1} ${code}`, { class: classes.get(index), rule: rest.join(" ") });
  }
  return rules;
}

/**
 * What one seed does to the game, decided before it plays so that the seed alone gives it: who joins late and who leaves, and,
 * by time in seconds since the start, each random press, hold, move, power cut and card visit.
 */
function plan(scenario, seed, seconds, { buttons, players }) {
  const random = randomNumbers(seed * 7919 + 17);
  const between = (min, max) => min + random() * (max - min);
  const pick = (list) => list[Math.floor(random() * list.length)];
  const field = scenario.field ?? { width: 80, height: 60 };
  // The inputs the scenario's own actions give a device, besides its buttons.
  const scripted = new Map();
  for (const a of scenario.actions ?? [])
    if (a.type === "input") scripted.set(a.device, new Set([...(scripted.get(a.device) ?? []), a.name]));
  const walked = scenario.devices.some((device) => device.player && players[device.player]);
  const devices = scenario.devices.map((device, i) => {
    // The root stays; another joins late or leaves early, by chance, unless the scenario says when.
    const joinsAt = device.joinsAt ?? (i > 0 && random() < 0.3 ? Math.round(between(5, seconds / 2)) : undefined);
    const leavesAt = device.leavesAt ??
      (i > 0 && random() < 0.2 ? Math.round(between(Math.max(seconds / 2, (joinsAt ?? 0) + 10), seconds)) : undefined);
    return { ...device, ...(joinsAt ? { joinsAt } : {}), ...(leavesAt && leavesAt < seconds ? { leavesAt } : {}) };
  });
  const acts = [];
  devices.forEach((device, i) => {
    if (device.device === false) return;
    const own = buttonsFor(buttons, device.className ?? "", device.deviceType);
    const pressed = [...new Set([...own.pressed, ...(scripted.get(i) ?? [])])];
    if (device.className && (pressed.length || own.held.length))
      for (let t = between(1, 15); t < seconds; t += between(1, 15)) {
        const held = own.held.length && (!pressed.length || random() < 0.3);
        acts.push(held
          ? { time: t, device: i, hold: pick(own.held), seconds: between(0.5, 5) }
          : { time: t, device: i, press: pick(pressed) });
      }
    // Without anyone that players.ts walks, every device but the root takes a few steps now and then; with them, the others
    // are where players.ts sends them, and stay.
    if (i > 0 && !walked)
      for (let t = between(10, 60); t < seconds; t += between(10, 60)) {
        const angle = between(0, 2 * Math.PI), far = between(1, 10);
        acts.push({ time: t, device: i, step: [Math.cos(angle) * far, Math.sin(angle) * far], field });
      }
    // Power cuts: about one in five minutes a device, one in fifteen the root, of 1 to 20 seconds.
    const mean = i ? 300 : 900;
    for (let t = -Math.log(1 - random()) * mean; t < seconds; t += -Math.log(1 - random()) * mean) {
      const off = between(1, 20);
      acts.push({ time: t, device: i, cut: off });
      t += off;
    }
  });
  // Each card is held to a reader now and then, for an input the scenario gives cards, and taken away again.
  const inputs = ["", ...new Set((scenario.actions ?? []).filter((a) => a.type === "present" && a.input).map((a) => a.input))];
  const cards = [...(scenario.cards ?? []), ...scenario.devices.flatMap((device) => device.cards ?? [])];
  cards.forEach((card, c) => {
    for (let t = between(5, 60); t < seconds; t += between(15, 60))
      acts.push({ time: t, card: c, input: pick(inputs), seconds: between(1, 5), pick: random() });
  });
  return { devices, acts: acts.sort((a, b) => a.time - b.time) };
}

/**
 * Plays `built`, a game the build made (`packageBytes`, `names`, `metadata`), on the project's `scenario.json` and `players.ts` in
 * `files`, once a seed of `seeds` for `minutes` of game time each, with Studio's engine `module`; `libraries` are TypeScript's, for
 * players.ts. `{ ok, findings, neverAccepted, journal, timeline, inDoubt }` (docs/tet.md#tet-test-folder---explore).
 */
export async function explore(module, built, files, { seeds, minutes, libraries }) {
  const given = scenarioValues(built.metadata, validateScenario(JSON.parse(files["scenario.json"])));
  // A list of names the scenario does not give is "1", "2" and so on, as few as the game takes, as the engine makes it for
  // `tet test` (docs/tutorial.md#scenariojson); the setup that the admin's way makes needs it said.
  const lists = (built.metadata?.keys ?? []).filter((key) => key.kind === "names" && !Object.hasOwn(given.values ?? {}, key.name))
    .map((key) => [key.name, Array.from({ length: key.min }, (_, i) => String(i + 1))]);
  const scenario = lists.length ? { ...given, values: { ...given.values, ...Object.fromEntries(lists) } } : given;
  const buttons = buttonsOf(files);
  const source = files["players.ts"];
  const compiled = source
    ? compilePlayers(source, libraries, {
        values: [],
        buttons: [...new Set(Object.values(buttons).flatMap((types) => Object.values(types).flatMap((b) => [...b.held, ...b.pressed])))],
      })
    : { diagnostics: [], code: "", lines: [] };
  const mistakes = compiled.diagnostics.map(normalizeDiagnostic).filter((d) => d.severity === "error");
  if (mistakes.length) throw Error("players.ts: " + mistakes.map((d) => d.message).join("; "));
  const players = compiled.code
    ? (await import("data:text/javascript," + encodeURIComponent(compiled.code + "\n//# sourceURL=players.js"))).default
    : {};
  const hex = Buffer.from(built.packageBytes).toString("hex");
  // The names table as the admin's page takes it, after the package's digest.
  const table = "TETNAMES1 " + createHash("sha256").update(built.packageBytes).digest("hex") + "\n" + (built.names ?? "");
  const seconds = minutes * 60;
  const expectedHours = built.metadata?.expectedHours ?? DEFAULT_HOURS;
  const rules = rulesOf(built.names ?? "");
  const applied = new Map();
  const findings = [];
  const journal = { bytesPerHour: 0 }, timeline = { peakBytes: 0 }, inDoubt = { assumeFailed: 0, assumeSucceeded: 0, seeds: [] };

  for (const seed of seeds) {
    const { devices, acts } = plan(scenario, seed, seconds, { buttons, players });
    const found = (finding) => findings.push({ seed, ...finding });
    const game = new SimulatedGame(module, {
      name: built.name ?? "explore", hex, names: table, buttons, players, lines: compiled.lines,
      scenario: { ...scenario, seed, devices },
    });
    // The god view's event log is for a page: nobody reads it here.
    game.note = () => {};
    // A visit a simulated player cannot make, as to a station that is off or was out of reach, is not made: no mistake of
    // players.ts.
    const present = game.present.bind(game);
    game.present = (...args) => { try { return present(...args); } catch { return undefined; } };
    const seen = new Set(), problems = new Map();
    const once = (key, finding) => {
      if (seen.has(key)) return;
      seen.add(key);
      found(finding);
    };
    let written = [];
    try {
      game.prepare();
      game.start();
      written = game.frame.devices.map((d) => d.journalWritten ?? 0);
      const due = [...acts];
      const later = [];
      const at = () => Math.round(game.time * 10) / 10;
      const on = (i) => game.frame.devices[i]?.on;
      // An act the engine refuses, such as an input to a device that has just gone off, is skipped.
      const attempt = (act) => { try { act(); } catch {} };
      while (game.time < seconds) {
        for (const list of [later, due])
          while (list.length && list[0].time <= game.time) {
            const a = list.shift();
            if (a.run) { attempt(a.run); continue; }
            if (a.cut !== undefined) {
              if (!on(a.device)) continue;
              game.power(a.device, false);
              later.push({ time: game.time + a.cut, run: () => {
                // Who players.ts walks walks again once the device is back.
                game.players.delete(a.device);
                game.power(a.device, true);
              } });
            } else if (a.card !== undefined) {
              const readers = game.frame.devices.filter((d) => d.on && d.reader);
              if (!readers.length) continue;
              const host = readers[Math.floor(a.pick * readers.length)].index;
              attempt(() => game.engine.present(a.card, host, a.input));
              later.push({ time: game.time + a.seconds, run: () => game.engine.withdraw(a.card) });
            } else if (!on(a.device) || game.frame.devices[a.device].taken) {
              continue;
            } else if (a.press !== undefined) attempt(() => game.engine.dispatch(a.device, a.press));
            else if (a.hold !== undefined) {
              attempt(() => game.engine.reading(a.device, a.hold, 1));
              later.push({ time: game.time + a.seconds, run: () => game.engine.reading(a.device, a.hold, 0) });
            } else if (a.step) {
              const d = game.frame.devices[a.device];
              const x = Math.min(a.field.width, Math.max(0, d.x + a.step[0])), y = Math.min(a.field.height, Math.max(0, d.y + a.step[1]));
              attempt(() => game.engine.move(a.device, x, y));
            }
            later.sort((p, q) => p.time - q.time);
          }
        game.step();
        if (game.problem) once("players", { kind: "players", time: at(), problem: game.problem });
        for (const d of game.frame.devices) {
          if (d.error) once(`error ${d.index} ${d.error}`, { kind: "hardError", time: at(), device: d.name, error: d.error });
          // A problem a device has for a while after it boots, such as waiting for its setup, counts once it lasts.
          const began = problems.get(d.index);
          if (!d.problem || began?.problem !== d.problem) problems.set(d.index, d.problem ? { problem: d.problem, time: at() } : undefined);
          else if (at() - began.time >= LASTING)
            once(`problem ${d.index} ${d.problem}`, { kind: "hardError", time: began.time, device: d.name, problem: d.problem });
          for (const v of d.violations ?? [])
            once(`invariant ${v.name}`, { kind: "invariant", time: at(), invariant: v.name, ...(v.threw ? { threw: true } : {}) });
          if ((d.timelineBytes ?? 0) > timeline.peakBytes)
            Object.assign(timeline, { peakBytes: d.timelineBytes, capacity: game.frame.timelineCapacity, seed });
        }
      }
    } catch (e) {
      // The engine failed, or the game could not be made ready: the seed ends here.
      found({ kind: "engine", time: Math.round(game.time * 10) / 10, error: String(e?.message ?? e) });
    }
    try {
      game.read();
      // A game that never began has nothing more to measure.
      if (game.startedAt === null) continue;
      const hours = Math.max(game.time, 1) / 3600;
      let failed = 0, succeeded = 0;
      for (const d of game.frame.devices) {
        const perHour = Math.round(((d.journalWritten ?? 0) - (written[d.index] ?? 0)) / hours);
        // The simulator's root is its first device.
        const capacity = journalBytes(d.deviceType, { root: d.index === 0, requiredRoot: built.metadata?.requiredRoot });
        const lasts = perHour ? +(capacity / perHour).toFixed(1) : null;
        // The journal that fills soonest.
        if (perHour && (journal.hours === undefined || lasts < journal.hours))
          Object.assign(journal, { bytesPerHour: perHour, device: d.name, seed, capacity, hours: lasts, expectedHours });
        if (d.device && perHour * expectedHours > capacity)
          found({ kind: "journal", device: d.name, bytesPerHour: perHour, capacity, hours: lasts, expectedHours });
        failed += d.givenUp?.[0] ?? 0;
        succeeded += d.givenUp?.[1] ?? 0;
      }
      inDoubt.assumeFailed += failed;
      inDoubt.assumeSucceeded += succeeded;
      if (failed || succeeded) inDoubt.seeds.push({ seed, assumeFailed: failed, assumeSucceeded: succeeded });
      for (const [cls, handler, count] of JSON.parse(game.engine.coverage())) {
        const key = `${cls} ${handler}`;
        applied.set(key, (applied.get(key) ?? 0) + count);
      }
    } finally {
      game.dispose();
    }
  }
  // A change of a runtime param is the organizer's, who does nothing here.
  const neverAccepted = [...rules].filter(([key, { rule }]) => !applied.has(key) && !rule.startsWith("param_")).map(([, rule]) => rule);
  const failing = new Set(["hardError", "invariant", "engine", "players", "journal"]);
  return {
    ok: !findings.some((f) => failing.has(f.kind)),
    seeds,
    minutes,
    findings,
    neverAccepted,
    journal,
    timeline,
    inDoubt,
  };
}
