import {validateScenario, validateAction, scenarioCards, commandLine} from "./scenario";
// Actual TET execution is inside the precompiled C++ module; this worker owns replay.
let engine: any,
  module: any,
  scenario: any,
  hex = "";
let actions: any[] = [];
let cursor = 0;
let eventId = 0;
const extra: any[] = [];
async function rebuild() {
  engine?.delete();
  engine = new module.TetSimulator(hex, JSON.stringify(scenario));
  cursor = 0;
  eventId = 0;
  extra.length = 0;
}
function action(a: any) {
  let accepted: boolean | undefined;
  const card = () => scenarioCards(scenario).indexOf(a.card);
  if (a.type === "input") accepted = engine.dispatch(a.device, a.name);
  else if (a.type === "move") engine.move(a.device, a.x, a.y);
  else if (a.type === "present")
    accepted =
      engine.present(card(), a.device, a.input ?? "tap").outcome ===
      "Committed";
  else if (a.type === "withdraw") engine.withdraw(card());
  else engine.command(commandLine(a));
  extra.push({
    id: `input-${eventId++}`,
    time: a.time,
    kind:
      a.type === "input"
        ? `Input: ${a.name}`
        : a.type === "move"
          ? "Device moved"
          : a.type === "present"
            ? `Card held: ${a.card}`
            : a.type === "withdraw"
              ? `Card taken away: ${a.card}`
              : `Game ${a.name}`,
    ...a,
    ...(accepted === undefined ? {} : { accepted }),
  });
}
function frame() {
  const f = JSON.parse(engine.readFrame());
  return {
    time: f.timeMs,
    duration: scenario.duration ?? 30000,
    state: {
      ...f,
      range: f.range,
      devices: f.devices.map((d: any) => ({
        ...d,
        id: d.index,
        state: {
          words: d.state,
          status: d.status,
          problem: d.problem,
          error: d.error,
          shown: d.shown,
        },
      })),
    },
    events: [
      ...(f.events ?? []).map((e: any, i: number) => ({
        ...e,
        id: String(e.id ?? `native-${i}`),
        time: e.time ?? e.timeMs ?? 0,
        kind: e.kind ?? "Runtime",
      })),
      ...extra,
    ],
  };
}
async function seek(time: number) {
  if (!Number.isFinite(time) || time < 0 || time > scenario.duration)
    throw new Error("Time outside scenario");
  // Schwi UI playback uses performance.now(); the device clock is integer milliseconds.
  time = Math.floor(time);
  if (time < frame().time) await rebuild();
  while (cursor < actions.length && actions[cursor].time <= time) {
    const a = actions[cursor++];
    engine.advanceTo(a.time);
    action(a);
  }
  engine.advanceTo(time);
  return frame();
}
self.onmessage = async ({ data: { id, method, args } }) => {
  try {
    let result;
    switch (method) {
      case "load": {
        hex = args[0];
        scenario = validateScenario(args[1]);
        // It can load nothing itself (simulator/isolated.js).
        const { script, wasm } = args[2];
        module ??= await (
          await import(
            /* @vite-ignore */ URL.createObjectURL(
              new Blob([script], { type: "text/javascript" }),
            )
          )
        ).default({
          locateFile: (name: string) => name,
          instantiateWasm: (imports: WebAssembly.Imports, done: Function) =>
            WebAssembly.instantiate(wasm as ArrayBuffer, imports).then((it) =>
              done(it.instance, it.module),
            ),
        });
        actions = structuredClone(scenario.actions ?? []).sort(
          (a: any, b: any) => a.time - b.time,
        );
        await rebuild();
        result = await seek(0);
        break;
      }
      case "seek":
        result = await seek(args[0]);
        break;
      case "dispatch": {
        const a = { ...args[0], time: frame().time };
        validateAction(a, scenario.devices.length, scenarioCards(scenario));
        if (actions.length >= 2048)
          throw new Error("Scenario action limit reached");
        action(a);
        actions.splice(cursor, 0, a);
        cursor++;
        result = frame();
        break;
      }
      case "trace":
        result = {
          version: 1,
          package: hex,
          scenario: { ...scenario, actions },
          frame: frame(),
          trace: JSON.parse(engine.exportTrace()),
        };
        break;
      default:
        throw new Error("Unknown simulator request");
    }
    self.postMessage({ id, result });
  } catch (error) {
    self.postMessage({
      id,
      error: error instanceof Error ? error.message : String(error),
    });
  }
};
