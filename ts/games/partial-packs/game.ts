import {
  definePackage, deviceClass, physical, event, all, runtime, seconds, transaction, number, Sum, Flag, defineGame,
} from "../authoring.js";

// A synthetic fixture for a partial root, not a port of any game (GhostBuster is ../ghostbuster): ticks and
// physical state (docs/rules.md and #physical-state), a request with a timeline event, and
// two transactions. A proton pack drains one charge a second and recharges ten a second while an open charger is near. Its
// trigger and battery are physical state the device adapter polls: holding the trigger fires the beam each second the
// pack has charge for it, the beam is off each second it is released, and `check` copies the battery into the pack's
// state. The local-only ticks merge (docs/rules.md); fire does not, as it adds to
// the game's shots, and turning the beam off is journaled alone, as it changes an advertised value. The game's `storm` warning reaches
// every pack, which shields itself if its battery holds at least 20 %.
//
// Two transactions change both sides (docs/rules.md). A pack buys 100 charge for
// 10 points at an open charger near it when its `buy` button is pressed (`sale`, loss: what a broken-off sale moved may
// vanish, never exist twice). A ghost worn down to no health by a beaming pack hands that pack its ectoplasm (`trap`,
// doubling: better a ghost counted twice than a bust lost).
export const game = defineGame({
  state: {
    local: { storms: number({ min: 0, max: 1000 }, 0) },
    global: { shots: Sum() },
  },
});

export const storm = game.timelineEvent("storm", { level: event.u32(0, 10) });
export const warn = game.request("warn", { level: event.u32(0, 10) });
game.on(warn, [game.state.local.storms.add(1), storm.send({ level: warn.data.level })])
  .precondition(game.state.local.storms.atMost(999));

export const charger = deviceClass({
  name: "charger",
  state: {
    local: {
      stock: number({ min: 0, max: 100_000 }, 100_000), // charge it can sell
      till: number({ min: 0, max: 100_000 }, 0),        // points it took
    },
    neighborhood: { open: number({ min: 0, max: 1 }, 1) },
  },
});
charger.on("close", charger.state.neighborhood.open.set(0)).precondition(charger.state.neighborhood.open.atLeast(1));
charger.on("open", charger.state.neighborhood.open.set(1)).precondition(charger.state.neighborhood.open.atMost(0));

export const pack = deviceClass({
  name: "pack",
  physical: {
    trigger: physical.Flag(),
    battery: physical.number({ min: 0, max: 100 }), // percent
  },
  state: {
    local: {
      charge: number({ min: 0, max: 360 }, 60),
      shots: number({ min: 0, max: 100000 }, 0),
      cell: number({ min: 0, max: 100 }, 0),     // the battery when last checked
      shielded: number({ min: 0, max: 1 }, 0),
      points: number({ min: 0, max: 1000 }, 30),
      trapped: number({ min: 0, max: 8 }, 0), // ectoplasm caught
      busted: number({ min: 0, max: 100 }, 0),
    },
    neighborhood: { beam: number({ min: 0, max: 1 }, 0) }, // advertised: what others would see of the beam
  },
});

export const ghost = deviceClass({
  name: "ghost",
  state: { local: {
    health: number({ min: 0, max: 20 }, 20),
    soul: number({ min: 0, max: 1 }, 1), // its own ectoplasm
  } },
});

/** Pays visitors; the organizer may change both during the game: what it pays, and up to how much in all. */
export const tent = deviceClass({
  name: "tent",
  params: { prize: runtime.number({ min: 1, max: 10 }, 2), most: runtime.number({ min: 0, max: 900 }, 2) },
  state: { local: { paid: number({ min: 0, max: 1000 }, 0) } },
});
tent.on("pay", tent.state.local.paid.add(tent.params.prize)).precondition(tent.state.local.paid.atMost(tent.params.most));

pack.every(seconds(1), pack.state.local.charge.subtractClamped(1)).precondition(pack.state.local.charge.atLeast(1));
pack.every(seconds(1), [pack.state.local.charge.subtract(5), pack.state.neighborhood.beam.set(1), pack.state.local.shots.add(1), game.state.global.shots.add(1)])
  .precondition(all(pack.physical.trigger.atLeast(1), pack.state.local.charge.atLeast(5)));
pack.every(seconds(1), pack.state.neighborhood.beam.set(0)).precondition(pack.physical.trigger.atMost(0));
const dock = charger.near.where(charger.state.neighborhood.open.atLeast(1));
// Clamped, so that with room reserved for a sale's charge it fills up to that room instead of being refused.
pack.every(seconds(1), pack.state.local.charge.addClamped(10)).precondition(all(dock, pack.state.local.charge.atMost(350)));
pack.on("check", pack.state.local.cell.set(pack.physical.battery)).precondition(pack.state.local.cell.atMost(100));
pack.on("survey", pack.state.local.points.add(1))
  .precondition(charger.near.where(charger.state.neighborhood.open.atLeast(1)).count().atLeast(2));
pack.on("alarm", warn.send({ level: 3 })).precondition(pack.state.local.shots.atMost(100000));
pack.on(storm, pack.state.local.shielded.set(1))
  .precondition(all(pack.physical.battery.atLeast(20), pack.state.local.shielded.atMost(0)));

// Transaction, loss: a pack buys 100 charge for 10 points at an open charger near it.
const shop = charger.near.where(charger.state.neighborhood.open.atLeast(1));
pack.on("buy", transaction({ onPart: "loss" })
  .request([pack.state.local.points.subtract(10), pack.state.local.charge.add(100)])
  .response(charger.state.neighborhood.open.atLeast(1), [charger.state.local.till.add(10), charger.state.local.stock.subtract(100)]))
  .precondition(all(shop, pack.state.local.points.atLeast(10), pack.state.local.charge.atMost(260)));

// A beaming pack in reach wears a ghost down; once it has no health, the ghost hands that pack its ectoplasm.
// Transaction, doubling: a broken-off trap may leave the ecto with both, and the ghost's next release tries again.
const buster = pack.far.where(pack.state.neighborhood.beam.atLeast(1));
ghost.every(seconds(1), ghost.state.local.health.subtract(1)).precondition(all(buster, ghost.state.local.health.atLeast(1)));
ghost.every(seconds(1), transaction({ onPart: "doubling" })
  .request(ghost.state.local.soul.subtract(1))
  .response(pack.state.local.trapped.atMost(7), [pack.state.local.trapped.add(1), pack.state.local.busted.add(1)]))
  .precondition(all(buster, ghost.state.local.health.atMost(0), ghost.state.local.soul.atLeast(1)));

export default definePackage({ classes: [charger, ghost, pack, tent], root: "partial",
  neighborhood: {
    advertiseEvery: seconds(1), leaveAfter: seconds(4),
    distance: { generic: { touch: -34, near: -42 } },
  },
  adapters: {
    charger: { generic: "./charger-generic.ts" }, ghost: { generic: "./ghost-generic.ts" }, pack: { generic: "./pack-generic.ts" },
    tent: { generic: "./tent-generic.ts" },
  } });
