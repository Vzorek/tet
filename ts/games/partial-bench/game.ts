import { definePackage, deviceClass, event, GCounter, number } from "../authoring.js";

// The board run's game (docs/rules.md, step 10): every partial-root runtime path the bench console can drive
// with its two buttons. A tap is a local event that contributes to an LVar and sends a request; the root's rule
// counts it and pushes a timeline event for every device, whose reaction counts the timeline event. A light toggles a neighborhood field and
// records what the device hears of its neighbours'.
export const referee = deviceClass({
  name: "referee", singleton: true,
  state: {
    local: { rings: number({ min: 0, max: 100000 }, 0) },
    environment: { taps: GCounter() },
  },
});

export const rang = referee.timelineEvent("rang", { n: event.u32(0, 100000) });
export const ring = referee.request("ring", { n: event.u32(0, 100000) });
referee.on(ring, [referee.state.local.rings.add(1), rang.send({ n: ring.data.n })])
  .precondition(referee.state.local.rings.atMost(99999));

export const panel = deviceClass({
  name: "panel",
  state: {
    local: {
      taps: number({ min: 0, max: 100000 }, 0),
      heard: number({ min: 0, max: 100000 }, 0),
      near: number({ min: 0, max: 1000 }, 0),
    },
    neighborhood: { lit: number({ min: 0, max: 1 }, 0) },
  },
});

panel.on("tap", [panel.state.local.taps.add(1), referee.state.environment.taps.add(1), ring.send({ n: panel.state.local.taps })])
  .precondition(panel.state.local.taps.atMost(99999));
panel.on(rang, panel.state.local.heard.add(1)).precondition(panel.state.local.heard.atMost(99999));
const lit = panel.far.sum(panel.state.neighborhood.lit);
panel.on("on", [panel.state.neighborhood.lit.set(1), panel.state.local.near.set(lit)]).precondition(panel.state.neighborhood.lit.atMost(0));
panel.on("off", [panel.state.neighborhood.lit.set(0), panel.state.local.near.set(lit)]).precondition(panel.state.neighborhood.lit.atLeast(1));

// A class the console has no device adapter for: a device assigned it while the root had not heard it stops with
// Error::Setup, which the board run uses to check the failure log.
export const sensor = deviceClass({
  name: "sensor",
  state: { local: { pings: number({ min: 0, max: 100000 }, 0) } },
});
sensor.on("ping", sensor.state.local.pings.add(1)).precondition(sensor.state.local.pings.atMost(99999));

export default definePackage({ classes: [referee, panel, sensor], root: "partial",
  adapters: { panel: { semaphore: "./panel-console.ts" }, referee: { semaphore: "./referee-console.ts" },
    sensor: { generic: "./sensor-generic.ts" } } });
