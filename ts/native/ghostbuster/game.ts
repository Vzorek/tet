import {
  definePackage, DeviceClass, object, local, neighborhood, environment, physical, event, neighbor, present, all,
  sequence, seconds,
} from "../authoring.js";

// Ticks and physical state (tet/docs/neighborhood-interactions.md#ticks and #physical-state), after GhostBuster.
// A proton pack drains one charge a second and recharges ten a second while an open charger is near. Its
// trigger and battery are physical state the device adapter polls: holding the trigger fires the beam each second the
// pack has charge for it, the beam is off each second it is released, and `check` copies the battery into the pack's
// state. The local-only ticks merge (tet/docs/neighborhood-interactions.md#tick-merging); fire does not, as it adds to
// the base's shots, and turning the beam off is journaled alone, as it changes an advertised value. The base's `storm` warning reaches
// every pack, which shields itself if its battery holds at least 20 %.
export const base = new DeviceClass("base", {
  state: object({
    storms: local.number({ min: 0, max: 1000 }, 0),
    shots: environment.GCounter(),
  }),
}, { singleton: true });

export const storm = base.notification("storm", { level: event.u32(0, 10) });
const warning = event.capture({ level: event.u32(0, 10) });
export const warn = base.request("warn", warning, base.state.storms.atMost(999),
  sequence(base.state.storms.add(1), storm.notify({ level: warning.level })));

export const charger = new DeviceClass("charger", {
  state: object({ open: neighborhood.number({ min: 0, max: 1 }, 1) }),
});
charger.registerEvent("close", charger.state.open.atLeast(1), charger.state.open.set(0));
charger.registerEvent("open", charger.state.open.atMost(0), charger.state.open.set(1));

export const pack = new DeviceClass("pack", {
  physical: object({
    trigger: physical.Flag(),
    battery: physical.number({ min: 0, max: 100 }), // percent
  }),
  state: object({
    charge: local.number({ min: 0, max: 360 }, 60),
    beam: neighborhood.number({ min: 0, max: 1 }, 0), // advertised: what others would see of the beam
    shots: local.number({ min: 0, max: 100000 }, 0),
    cell: local.number({ min: 0, max: 100 }, 0),     // the battery when last checked
    shielded: local.number({ min: 0, max: 1 }, 0),
  }),
});

pack.tick("drain", seconds(1), pack.state.charge.atLeast(1), pack.state.charge.subtractClamped(1));
const dock = neighbor(charger, { range: "near", where: charger.state.open.atLeast(1) });
pack.tick("recharge", seconds(1), dock, all(present(dock), pack.state.charge.atMost(350)), pack.state.charge.add(10));
pack.tick("fire", seconds(1), all(pack.physical.trigger.atLeast(1), pack.state.charge.atLeast(5)),
  sequence(pack.state.charge.subtract(5), pack.state.beam.set(1), pack.state.shots.add(1), base.state.shots.add(1)));
pack.tick("idle", seconds(1), pack.physical.trigger.atMost(0), pack.state.beam.set(0));
pack.registerEvent("check", pack.state.cell.atMost(100), pack.state.cell.set(pack.physical.battery));
pack.registerEvent("alarm", pack.state.shots.atMost(100000), warn.send({ level: 3 }));
pack.on(storm, all(pack.physical.battery.atLeast(20), pack.state.shielded.atMost(0)), pack.state.shielded.set(1));

export default definePackage({ classes: [base, charger, pack], root: "partial",
  neighborhood: {
    advertiseEvery: seconds(1), leaveAfter: seconds(4),
    distance: { generic: { touch: -34, near: -42 } },
  },
  adapters: { charger: { generic: "./charger-generic.ts" }, pack: { generic: "./pack-generic.ts" } } });
