import { definePackage, DeviceClass, object, local, neighborhood, environment, event, observe, sequence } from "../authoring.js";

// The board run's game (tet/docs/partial-root-games.md, step 10): every partial-root runtime path the bench console can drive
// with its two buttons. A tap is a local event that contributes to an LVar and sends a request; the root's rule
// counts it and pushes a timeline event for every device, whose reaction counts the timeline event. A light toggles a neighborhood field and
// records what the device hears of its neighbours'.
export const referee = new DeviceClass("referee", {
  state: object({
    rings: local.number({ min: 0, max: 100000 }, 0),
    taps: environment.GCounter(),
  }),
}, { singleton: true });

export const rang = referee.timelineEvent("rang", { n: event.u32(0, 100000) });
const rung = event.capture({ n: event.u32(0, 100000) });
export const ring = referee.request("ring", rung, referee.state.rings.atMost(99999),
  sequence(referee.state.rings.add(1), rang.push({ n: rung.n })));

export const panel = new DeviceClass("panel", {
  state: object({
    taps: local.number({ min: 0, max: 100000 }, 0),
    heard: local.number({ min: 0, max: 100000 }, 0),
    lit: neighborhood.number({ min: 0, max: 1 }, 0),
    near: local.number({ min: 0, max: 1000 }, 0),
  }),
});

panel.registerEvent("tap", panel.state.taps.atMost(99999),
  sequence(panel.state.taps.add(1), referee.state.taps.add(1), ring.send({ n: panel.state.taps })));
panel.on(rang, panel.state.heard.atMost(99999), panel.state.heard.add(1));
const lit = event.capture({ others: observe.neighborhood.sum(panel.state.lit) });
panel.registerEvent("on", lit, panel.state.lit.atMost(0), sequence(panel.state.lit.set(1), panel.state.near.set(lit.others)));
panel.registerEvent("off", lit, panel.state.lit.atLeast(1), sequence(panel.state.lit.set(0), panel.state.near.set(lit.others)));

// A class the console has no device adapter for: a device assigned it while the root had not heard it stops with
// Error::Setup, which the board run uses to check the failure log.
export const sensor = new DeviceClass("sensor", {
  state: object({ pings: local.number({ min: 0, max: 100000 }, 0) }),
});
sensor.registerEvent("ping", sensor.state.pings.atMost(99999), sensor.state.pings.add(1));

export default definePackage({ classes: [referee, panel, sensor], root: "partial",
  adapters: { panel: { "c3-console": "./panel-console.ts" }, referee: { "c3-console": "./referee-console.ts" },
    sensor: { generic: "./sensor-generic.ts" } } });
