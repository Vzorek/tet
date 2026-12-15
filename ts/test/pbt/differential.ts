import fc from "fast-check";
import { pressButton, setupValues, type Game } from "./game-ir.js";
import type { EngineModule } from "./harness.js";
import { advance, button, newDevice, press, type Device, type Step } from "./reference.js";

// Plays a generated game on the devices' engine (simulator/, the runtime itself) and on the reference interpreter
// (reference.ts), side by side, and compares each device's state after every input and at the end.

/** A press of a device's button, `second` seconds into the game. */
export interface Action { device: number; button: number; second: number }

/** When the organizer starts the game, in the engine's ms. */
const startAt = 500;

/**
 * Each input's offset into its second, all different, so that no two inputs, and no input and timer (whose delays are
 * whole seconds), fall at the same time; ticks fall on whole seconds.
 */
export const offset = (index: number) => 100 + (index * 37) % 800;

/** The buttons of a class's device adapter, as the reference presses them. */
export function buttonsOf(game: Game, device: number): { label: string; input?: string; values?: number[] }[] {
  const cls = game.classes[device];
  return [
    ...cls.rules.flatMap(rule => rule.trigger.k === "button" ? [{ label: rule.trigger.name }] : []),
    ...cls.inputs.flatMap(input => input.presses.map(values => ({ label: pressButton(input, values), input: input.name, values }))),
  ];
}

/** Presses on random devices and buttons, in time order; often one button many times, to reach what counts. */
export function actionsArbitrary(game: Game): fc.Arbitrary<Action[]> {
  const action = fc.record({
    device: fc.integer({ min: 0, max: game.classes.length - 1 }),
    button: fc.nat(),
    gap: fc.integer({ min: 0, max: 3 }),
  });
  return fc.array(action, { minLength: 1, maxLength: 40 }).map(list => {
    let second = 1;
    return list.map(({ device, button, gap }) => {
      second += gap;
      return { device, button: button % buttonsOf(game, device).length, second };
    });
  });
}

export interface Play {
  /** Each difference between the engine and the reference, in words. */
  mismatches: string[];
  /** What the reference ran, by device. */
  steps: Step[][];
  /** Two events at one time, which the reference cannot order: such a play proves nothing. */
  ambiguous: boolean;
  /** How often each rule applied on the engine, by class index and rule index (from its names table). */
  applied: Map<string, number>;
  /** How many values were compared. */
  compared: number;
}

/** The names table's values and events by class (docs/compiler.md): `class <i> <name>`, `value <i> <code> <name>`. */
function readNames(names: string) {
  const classes = new Map<string, string>(), values = new Map<string, Map<number, string>>(), events = new Map<string, Map<number, string>>();
  for (const line of names.split("\n")) {
    const [kind, index, code, ...rest] = line.split(" ");
    if (kind === "class") classes.set(index, code);
    if (kind === "value") {
      if (!values.has(index)) values.set(index, new Map());
      values.get(index)!.set(Number(code), rest.join(" "));
    }
    if (kind === "event") {
      if (!events.has(index)) events.set(index, new Map());
      events.get(index)!.set(Number(code), rest.join(" "));
    }
  }
  return { classes, values, events };
}

export function play(game: Game, actions: Action[], bytes: Uint8Array, names: string, engine: EngineModule): Play {
  const table = readNames(names);
  const scenario = {
    seed: 1, trace: false,
    devices: [{ name: "Root", className: "game", x: 0, y: 0 },
      ...game.classes.map((cls, i) => ({ name: `D${i}`, className: cls.name, x: 1 + i, y: 0, values: Object.fromEntries(setupValues(cls)) }))],
  };
  const sim = new engine.TetSimulator(Buffer.from(bytes).toString("hex"), JSON.stringify(scenario));
  const devices: Device[] = game.classes.map(cls => newDevice(cls));
  const steps: Step[][] = game.classes.map(() => []);
  const mismatches: string[] = [];
  let ambiguous = false, compared = 0;
  const clock = devices.map(() => 0);
  const catchUp = (i: number, time: number) => {
    if (advance(devices[i], clock[i], time, steps[i]).ambiguous) ambiguous = true;
    clock[i] = time;
  };
  const compare = (when: string) => {
    const frame = JSON.parse(sim.readFrame()) as { devices: { index: number; fields: [number, number][]; classIndex: number | null; error: string | null; problem: string }[] };
    for (const [i, device] of devices.entries()) {
      if (device.inexact) continue;
      const seen = frame.devices[i + 1];
      if (seen.error) { mismatches.push(`${when}: D${i} stopped with ${seen.error}`); continue; }
      const classIndex = [...table.classes].find(([, name]) => name === device.cls.name)?.[0];
      const codes = classIndex === undefined ? undefined : table.values.get(classIndex);
      if (!codes) { mismatches.push(`${when}: class ${device.cls.name} is not in the names table`); continue; }
      const byName = new Map(seen.fields.map(([code, value]) => [codes.get(code), value]));
      for (const field of device.cls.fields) {
        if (!byName.has(field.name)) continue;
        const expected = device.values.get(field.name)!, actual = BigInt(byName.get(field.name)!);
        compared++;
        if (expected !== actual) mismatches.push(`${when}: D${i} ${field.name} is ${actual}, the reference says ${expected}`);
      }
    }
  };
  try {
    sim.advanceTo(startAt);
    sim.command("start");
    for (const [index, action] of actions.entries()) {
      const time = action.second * 1000 + offset(index);
      for (const i of devices.keys()) catchUp(i, time);
      sim.advanceTo(startAt + time);
      const choice = buttonsOf(game, action.device)[action.button];
      const accepted = sim.dispatch(action.device + 1, choice.label);
      const expected = choice.input ? press(devices[action.device], choice.input, choice.values!, time, steps[action.device], choice.label)
        : button(devices[action.device], choice.label, time, steps[action.device]);
      const when = `after press ${index} (${choice.label} on D${action.device} at ${time} ms)`;
      if (accepted !== expected && !devices[action.device].inexact) {
        mismatches.push(`${when}: the engine ${accepted ? "applied" : "refused"} it, the reference ${expected ? "applies" : "refuses"} it`);
      }
      compare(when);
      if (mismatches.length) break;
    }
    if (!mismatches.length) {
      const end = ((actions.at(-1)?.second ?? 0) + 12) * 1000 + 950;
      for (const i of devices.keys()) catchUp(i, end);
      sim.advanceTo(startAt + end);
      compare(`at the end (${end} ms)`);
    }
    const applied = new Map<string, number>();
    for (const [classCode, handler, count] of JSON.parse(sim.coverage()) as [number, number, number][]) {
      applied.set(`${classCode} ${handler}`, count);
    }
    return { mismatches, steps, ambiguous, applied, compared };
  } finally {
    sim.delete();
  }
}
