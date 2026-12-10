import { definePackage, deviceClass, local, neighborhood, environment, event } from "../authoring.js";

// The board run's game (tet/docs/partial-root-games.md, step 10): every partial-root runtime path the bench console can drive
// with its two buttons. A tap is a local event that contributes to an LVar and sends a request; the root's rule
// counts it and pushes a timeline event for every device, whose reaction counts the timeline event. A light toggles a neighborhood field and
// records what the device hears of its neighbours'.
export const referee = deviceClass({
  name: "referee", singleton: true,
  state: {
    rings: local.number({ min: 0, max: 100000 }, 0),
    taps: environment.GCounter(),
  },
});

export const rang = referee.timelineEvent("rang", { n: event.u32(0, 100000) });
export const ring = referee.request("ring", { n: event.u32(0, 100000) });
referee.on(ring, [referee.state.rings.add(1), rang.send({ n: ring.data.n })])
  .precondition(referee.state.rings.atMost(99999));

export const panel = deviceClass({
  name: "panel",
  state: {
    taps: local.number({ min: 0, max: 100000 }, 0),
    heard: local.number({ min: 0, max: 100000 }, 0),
    lit: neighborhood.number({ min: 0, max: 1 }, 0),
    near: local.number({ min: 0, max: 1000 }, 0),
  },
});

panel.on("tap", [panel.state.taps.add(1), referee.state.taps.add(1), ring.send({ n: panel.state.taps })])
  .precondition(panel.state.taps.atMost(99999));
panel.on(rang, panel.state.heard.add(1)).precondition(panel.state.heard.atMost(99999));
const lit = panel.far.sum(panel.state.lit);
panel.on("on", [panel.state.lit.set(1), panel.state.near.set(lit)]).precondition(panel.state.lit.atMost(0));
panel.on("off", [panel.state.lit.set(0), panel.state.near.set(lit)]).precondition(panel.state.lit.atLeast(1));

// A class the console has no device adapter for: a device assigned it while the root had not heard it stops with
// Error::Setup, which the board run uses to check the failure log.
export const sensor = deviceClass({
  name: "sensor",
  state: { pings: local.number({ min: 0, max: 100000 }, 0) },
});
sensor.on("ping", sensor.state.pings.add(1)).precondition(sensor.state.pings.atMost(99999));

export default definePackage({ classes: [referee, panel, sensor], root: "partial",
  adapters: { panel: { semaphore: "./panel-console.ts" }, referee: { semaphore: "./referee-console.ts" },
    sensor: { generic: "./sensor-generic.ts" } } });
