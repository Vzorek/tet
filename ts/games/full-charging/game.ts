import {
  definePackage, deviceClass, local, neighborhood, physical, event, guards,
  all, seconds, self, invariant, total,
} from "../authoring.js";

// The charging and partial-packs neighborhood interactions under a full root (tet/docs/neighborhood-interactions.md#both-
// kinds-of-root): the same neighbor table, bindings, stale reads, entering and leaving, ticks and physical state as
// under a partial root. Neighborhood values travel on the advertisement; each event a device makes is an operation of
// its own history, with what it read recorded in it. remoteReconciliation is "never": nothing but the device's own
// events writes its state, so its local and neighborhood parts are final.
//
// A charger advertises whether it is open and how much charge a draw gives. A pack docks when an open charger comes
// near (`arrive`) and undocks when it leaves (`depart`). It drains one charge a
// second and recharges ten a second while an open charger is near; holding its trigger (physical) fires the beam each
// second it has charge, releasing it turns the beam off. `draw` takes charge from the nearest open charger heard in the
// last 10 s, `survey` notes the best level in reach if every charger it counts was heard in the last 10 s, `check`
// copies the battery (physical) into the state, `watch` the device id a charger advertises as its warden (`guard`), in
// six bytes, into a device id field. The organizer's `warn` pushes a storm, and every pack whose battery holds
// at least 20 % shields itself. The root warns the organizer (tet/docs/neighborhood-interactions.md#game-invariants)
// when a pack counts more departures than arrivals, or when the packs hold more than 5,000 charge in all.
export const base = deviceClass({
  name: "base", singleton: true,
  state: {
    storms: local.number({ min: 0, max: 1000 }, 0),
  },
});

export const storm = base.timelineEvent("storm", { n: event.u32(0, 1000) });
base.on("warn", [base.state.storms.add(1), storm.send({ n: base.state.storms })])
  .precondition(base.state.storms.atMost(999));

export const charger = deviceClass({
  name: "charger",
  state: {
    open: neighborhood.number({ min: 0, max: 1 }, 1),
    level: neighborhood.number({ min: 0, max: 100 }, 10), // charge one draw gives
    warden: neighborhood.device(), // the charger itself, once it guards
  },
});
charger.on("guard", charger.state.warden.set(self.id)).precondition(charger.state.warden.absent());
charger.on("close", charger.state.open.set(0)).precondition(charger.state.open.atLeast(1));
charger.on("open", charger.state.open.set(1)).precondition(charger.state.open.atMost(0));
charger.on("boost", charger.state.level.add(10)).precondition(charger.state.level.atMost(90));

export const pack = deviceClass({
  name: "pack",
  physical: {
    trigger: physical.Flag(),
    battery: physical.number({ min: 0, max: 100 }), // percent
  },
  state: {
    charge: local.number({ min: 0, max: 1000 }, 60),
    beam: neighborhood.number({ min: 0, max: 1 }, 0), // advertised nowhere: no class reads it
    shots: local.number({ min: 0, max: 100_000 }, 0),
    docked: local.number({ min: 0, max: 1000 }, 0),   // arrivals at an open charger
    undocked: local.number({ min: 0, max: 1000 }, 0), // departures from one
    returns: local.number({ min: 0, max: 1000 }, 0),  // arrivals after the first
    parted: local.number({ min: 0, max: 1000 }, 0),   // departures after a return
    station: local.device(), // the charger last docked at
    best: local.number({ min: 0, max: 100 }, 0),      // the best level last surveyed
    cell: local.number({ min: 0, max: 100 }, 0),      // the battery when last checked
    shielded: local.number({ min: 0, max: 1 }, 0),
    ward: local.device(), // the warden a charger advertised
  },
});

const dock = charger.near.where(charger.state.open.atLeast(1));
// A pack's arrivals after its first count as returns, and its departures after a return as partings: each arm is an
// event of its own, which the root replays (tet/docs/neighborhood-interactions.md#encounters).
pack.onEnter(dock, (self, station) => guards()
  .when(self.state.docked.atMost(0), [self.state.docked.add(1), self.state.station.set(station.id)])
  .when(all(self.state.docked.atMost(999), self.state.returns.atMost(999)),
    [self.state.docked.add(1), self.state.station.set(station.id), self.state.returns.add(1)]));
pack.onLeave(dock, self => guards()
  .when(all(self.state.returns.atMost(0), self.state.undocked.atMost(999)), self.state.undocked.add(1))
  .when(all(self.state.undocked.atMost(999), self.state.parted.atMost(999)),
    [self.state.undocked.add(1), self.state.parted.add(1)]));

pack.every(seconds(1), pack.state.charge.subtractClamped(1)).precondition(pack.state.charge.atLeast(1));
const near = charger.near.where(charger.state.open.atLeast(1));
pack.every(seconds(1), pack.state.charge.addClamped(10)).precondition(all(near, pack.state.charge.atMost(990)));
pack.every(seconds(1), [pack.state.charge.subtract(5), pack.state.beam.set(1), pack.state.shots.add(1)])
  .precondition(all(pack.physical.trigger.atLeast(1), pack.state.charge.atLeast(5)));
pack.every(seconds(1), pack.state.beam.set(0))
  .precondition(all(pack.physical.trigger.atMost(0), pack.state.beam.atLeast(1)));

const plug = charger.far.where(charger.state.open.atLeast(1));
pack.on("draw", pack.state.charge.add(plug.state.level))
  .precondition(all(plug, plug.state.level.heardWithin(seconds(10)), pack.state.charge.atMost(900)));

const level = charger.far.max(charger.state.level);
pack.on("survey", pack.state.best.set(level)).precondition(all(level.atLeast(1), level.heardWithin(seconds(10))));

pack.on("watch", pack.state.ward.set(plug.state.warden)).precondition(all(plug, pack.state.ward.absent()));

pack.on("check", pack.state.cell.set(pack.physical.battery)).precondition(pack.state.cell.atMost(100));
pack.on(storm, pack.state.shielded.set(1))
  .precondition(all(pack.physical.battery.atLeast(20), pack.state.shielded.atMost(0)));
pack.invariant("each departure follows an arrival", state => state.undocked <= state.docked);

export default definePackage({ classes: [base, charger, pack], root: "full", allowPause: true, pausedEvents: "discard",
  neighborhood: {
    advertiseEvery: seconds(1), leaveAfter: seconds(4),
    distance: { generic: { touch: -34, near: -42 } }, // up to 1 m and 3 m in full_neighbor_schwi_tests' field
  },
  adapters: {
    base: { generic: "./base-generic.ts", "s3-root": "./base-s3-root.ts" },
    charger: { generic: "../charging/charger-generic.ts" },
    pack: { generic: "./pack-generic.ts" },
  },
  invariants: [invariant("charge in play stays under 5,000", total(pack.state.charge).atMost(5000))] });
