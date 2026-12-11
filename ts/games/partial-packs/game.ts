import {
  definePackage, deviceClass, local, neighborhood, environment, physical, event, all,
  runtime, seconds, transaction,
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
export const base = deviceClass({
  name: "base", singleton: true,
  state: {
    storms: local.number({ min: 0, max: 1000 }, 0),
    shots: environment.GCounter(),
  },
});

export const storm = base.timelineEvent("storm", { level: event.u32(0, 10) });
export const warn = base.request("warn", { level: event.u32(0, 10) });
base.on(warn, [base.state.storms.add(1), storm.send({ level: warn.data.level })])
  .precondition(base.state.storms.atMost(999));

export const charger = deviceClass({
  name: "charger",
  state: {
    open: neighborhood.number({ min: 0, max: 1 }, 1),
    stock: local.number({ min: 0, max: 100_000 }, 100_000), // charge it can sell
    till: local.number({ min: 0, max: 100_000 }, 0),        // points it took
  },
});
charger.on("close", charger.state.open.set(0)).precondition(charger.state.open.atLeast(1));
charger.on("open", charger.state.open.set(1)).precondition(charger.state.open.atMost(0));

export const pack = deviceClass({
  name: "pack",
  physical: {
    trigger: physical.Flag(),
    battery: physical.number({ min: 0, max: 100 }), // percent
  },
  state: {
    charge: local.number({ min: 0, max: 360 }, 60),
    beam: neighborhood.number({ min: 0, max: 1 }, 0), // advertised: what others would see of the beam
    shots: local.number({ min: 0, max: 100000 }, 0),
    cell: local.number({ min: 0, max: 100 }, 0),     // the battery when last checked
    shielded: local.number({ min: 0, max: 1 }, 0),
    points: local.number({ min: 0, max: 1000 }, 30),
    trapped: local.number({ min: 0, max: 8 }, 0), // ectoplasm caught
    busted: local.number({ min: 0, max: 100 }, 0),
  },
});

export const ghost = deviceClass({
  name: "ghost",
  state: {
    health: local.number({ min: 0, max: 20 }, 20),
    soul: local.number({ min: 0, max: 1 }, 1), // its own ectoplasm
  },
});

/** Pays visitors; the organizer may change both during the game: what it pays, and up to how much in all. */
export const tent = deviceClass({
  name: "tent",
  params: { prize: runtime.number({ min: 1, max: 10 }, 2), most: runtime.number({ min: 0, max: 900 }, 2) },
  state: { paid: local.number({ min: 0, max: 1000 }, 0) },
});
tent.on("pay", tent.state.paid.add(tent.params.prize)).precondition(tent.state.paid.atMost(tent.params.most));

pack.every(seconds(1), pack.state.charge.subtractClamped(1)).precondition(pack.state.charge.atLeast(1));
pack.every(seconds(1), [pack.state.charge.subtract(5), pack.state.beam.set(1), pack.state.shots.add(1), base.state.shots.add(1)])
  .precondition(all(pack.physical.trigger.atLeast(1), pack.state.charge.atLeast(5)));
pack.every(seconds(1), pack.state.beam.set(0)).precondition(pack.physical.trigger.atMost(0));
const dock = charger.near.where(charger.state.open.atLeast(1));
// Clamped, so that with room reserved for a sale's charge it fills up to that room instead of being refused.
pack.every(seconds(1), pack.state.charge.addClamped(10)).precondition(all(dock, pack.state.charge.atMost(350)));
pack.on("check", pack.state.cell.set(pack.physical.battery)).precondition(pack.state.cell.atMost(100));
pack.on("survey", pack.state.points.add(1))
  .precondition(charger.near.where(charger.state.open.atLeast(1)).count().atLeast(2));
pack.on("alarm", warn.send({ level: 3 })).precondition(pack.state.shots.atMost(100000));
pack.on(storm, pack.state.shielded.set(1))
  .precondition(all(pack.physical.battery.atLeast(20), pack.state.shielded.atMost(0)));

// Transaction, loss: a pack buys 100 charge for 10 points at an open charger near it.
const shop = charger.near.where(charger.state.open.atLeast(1));
pack.on("buy", transaction({ onPart: "loss" })
  .move(pack.state.points, charger.state.till, 10)
  .move(charger.state.stock, pack.state.charge, 100)
  .response(charger.state.open.atLeast(1), []))
  .precondition(all(shop, pack.state.points.atLeast(10), pack.state.charge.atMost(260)));

// A beaming pack in reach wears a ghost down; once it has no health, the ghost hands that pack its ectoplasm.
// Transaction, doubling: a broken-off trap may leave the ecto with both, and the ghost's next release tries again.
const buster = pack.far.where(pack.state.beam.atLeast(1));
ghost.every(seconds(1), ghost.state.health.subtract(1)).precondition(all(buster, ghost.state.health.atLeast(1)));
ghost.every(seconds(1), transaction({ onPart: "doubling" })
  .move(ghost.state.soul, pack.state.trapped, 1)
  .response(pack.state.trapped.atMost(7), pack.state.busted.add(1)))
  .precondition(all(buster, ghost.state.health.atMost(0), ghost.state.soul.atLeast(1)));

export default definePackage({ classes: [base, charger, ghost, pack, tent], root: "partial",
  neighborhood: {
    advertiseEvery: seconds(1), leaveAfter: seconds(4),
    distance: { generic: { touch: -34, near: -42 } },
  },
  adapters: {
    charger: { generic: "./charger-generic.ts" }, ghost: { generic: "./ghost-generic.ts" }, pack: { generic: "./pack-generic.ts" },
    tent: { generic: "./tent-generic.ts" },
  } });
