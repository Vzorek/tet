import {
  definePackage, DeviceClass, object, local, neighborhood, environment, physical, event, neighbor, present, all,
  sequence, seconds, transaction,
} from "../authoring.js";

// A synthetic fixture for a partial root, not a port of any game (GhostBuster is ../ghostbuster): ticks and
// physical state (tet/docs/neighborhood-interactions.md#ticks and #physical-state), a request with a timeline event, and
// two transactions. A proton pack drains one charge a second and recharges ten a second while an open charger is near. Its
// trigger and battery are physical state the device adapter polls: holding the trigger fires the beam each second the
// pack has charge for it, the beam is off each second it is released, and `check` copies the battery into the pack's
// state. The local-only ticks merge (tet/docs/neighborhood-interactions.md#tick-merging); fire does not, as it adds to
// the base's shots, and turning the beam off is journaled alone, as it changes an advertised value. The base's `storm` warning reaches
// every pack, which shields itself if its battery holds at least 20 %.
//
// Two transactions change both sides (tet/docs/neighborhood-interactions.md#transactions). A pack buys 100 charge for
// 10 points at an open charger near it when its `buy` button is pressed (`sale`, loss: what a broken-off sale moved may
// vanish, never exist twice). A ghost worn down to no health by a beaming pack hands that pack its ectoplasm (`trap`,
// doubling: better a ghost counted twice than a bust lost).
export const base = new DeviceClass("base", {
  state: object({
    storms: local.number({ min: 0, max: 1000 }, 0),
    shots: environment.GCounter(),
  }),
}, { singleton: true });

export const storm = base.timelineEvent("storm", { level: event.u32(0, 10) });
const warning = event.capture({ level: event.u32(0, 10) });
export const warn = base.request("warn", warning, base.state.storms.atMost(999),
  sequence(base.state.storms.add(1), storm.push({ level: warning.level })));

export const charger = new DeviceClass("charger", {
  state: object({
    open: neighborhood.number({ min: 0, max: 1 }, 1),
    stock: local.number({ min: 0, max: 100_000 }, 100_000), // charge it can sell
    till: local.number({ min: 0, max: 100_000 }, 0),        // points it took
  }),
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
    points: local.number({ min: 0, max: 1000 }, 30),
    trapped: local.number({ min: 0, max: 8 }, 0), // ectoplasm caught
    busted: local.number({ min: 0, max: 100 }, 0),
  }),
});

export const ghost = new DeviceClass("ghost", {
  state: object({
    health: local.number({ min: 0, max: 20 }, 20),
    soul: local.number({ min: 0, max: 1 }, 1), // its own ectoplasm
  }),
});

pack.tick("drain", seconds(1), pack.state.charge.atLeast(1), pack.state.charge.subtractClamped(1));
const dock = neighbor(charger, { range: "near", where: charger.state.open.atLeast(1) });
// Clamped, so that with room reserved for a sale's charge it fills up to that room instead of being refused.
pack.tick("recharge", seconds(1), dock, all(present(dock), pack.state.charge.atMost(350)),
  pack.state.charge.addClamped(10));
pack.tick("fire", seconds(1), all(pack.physical.trigger.atLeast(1), pack.state.charge.atLeast(5)),
  sequence(pack.state.charge.subtract(5), pack.state.beam.set(1), pack.state.shots.add(1), base.state.shots.add(1)));
pack.tick("idle", seconds(1), pack.physical.trigger.atMost(0), pack.state.beam.set(0));
pack.registerEvent("check", pack.state.cell.atMost(100), pack.state.cell.set(pack.physical.battery));
pack.registerEvent("alarm", pack.state.shots.atMost(100000), warn.send({ level: 3 }));
pack.on(storm, all(pack.physical.battery.atLeast(20), pack.state.shielded.atMost(0)), pack.state.shielded.set(1));

// Transaction, loss: a pack buys 100 charge for 10 points at an open charger near it.
export const sale = transaction("sale", { initiator: pack, responder: charger, onPart: "loss" });
sale.move(pack.state.points, charger.state.till, 10);
sale.move(charger.state.stock, pack.state.charge, 100);
sale.respond(charger.state.open.atLeast(1));
const shop = neighbor(charger, { range: "near", where: charger.state.open.atLeast(1) });
pack.registerEvent("buy", shop, all(present(shop), pack.state.points.atLeast(10), pack.state.charge.atMost(260)),
  sale.start(shop));

// A beaming pack in reach wears a ghost down; once it has no health, the ghost hands that pack its ectoplasm.
// Transaction, doubling: a broken-off trap may leave the ecto with both, and the ghost's next release tries again.
export const trap = transaction("trap", { initiator: ghost, responder: pack, onPart: "doubling" });
trap.move(ghost.state.soul, pack.state.trapped, 1);
trap.respond(pack.state.trapped.atMost(7), pack.state.busted.add(1));
const buster = neighbor(pack, { where: pack.state.beam.atLeast(1) });
ghost.tick("hit", seconds(1), buster, all(present(buster), ghost.state.health.atLeast(1)), ghost.state.health.subtract(1));
ghost.tick("release", seconds(1), buster,
  all(present(buster), ghost.state.health.atMost(0), ghost.state.soul.atLeast(1)), trap.start(buster));

export default definePackage({ classes: [base, charger, ghost, pack], root: "partial",
  neighborhood: {
    advertiseEvery: seconds(1), leaveAfter: seconds(4),
    distance: { generic: { touch: -34, near: -42 } },
  },
  adapters: {
    charger: { generic: "./charger-generic.ts" }, ghost: { generic: "./ghost-generic.ts" }, pack: { generic: "./pack-generic.ts" },
  } });
