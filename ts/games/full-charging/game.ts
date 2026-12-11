import {
  definePackage, deviceClass, physical, event, guards, all, seconds, self, invariant, total, device, number,
} from "../authoring.js";

// The charging and partial-packs neighborhood interactions under a full root (docs/full-root.md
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
// at least 20 % shields itself. The root warns the organizer (docs/rules.md)
// when a pack counts more departures than arrivals, or when the packs hold more than 5,000 charge in all.
export const base = deviceClass({
  name: "base", singleton: true,
  state: { local: {
    storms: number({ min: 0, max: 1000 }, 0),
  } },
});

export const storm = base.timelineEvent("storm", { n: event.u32(0, 1000) });
base.on("warn", [base.state.local.storms.add(1), storm.send({ n: base.state.local.storms })])
  .precondition(base.state.local.storms.atMost(999));

export const charger = deviceClass({
  name: "charger",
  state: { neighborhood: {
    open: number({ min: 0, max: 1 }, 1),
    level: number({ min: 0, max: 100 }, 10), // charge one draw gives
    warden: device(), // the charger itself, once it guards
  } },
});
charger.on("guard", charger.state.neighborhood.warden.set(self.id)).precondition(charger.state.neighborhood.warden.absent());
charger.on("close", charger.state.neighborhood.open.set(0)).precondition(charger.state.neighborhood.open.atLeast(1));
charger.on("open", charger.state.neighborhood.open.set(1)).precondition(charger.state.neighborhood.open.atMost(0));
charger.on("boost", charger.state.neighborhood.level.add(10)).precondition(charger.state.neighborhood.level.atMost(90));

export const pack = deviceClass({
  name: "pack",
  physical: {
    trigger: physical.Flag(),
    battery: physical.number({ min: 0, max: 100 }), // percent
  },
  state: {
    local: {
      charge: number({ min: 0, max: 1000 }, 60),
      shots: number({ min: 0, max: 100_000 }, 0),
      docked: number({ min: 0, max: 1000 }, 0),   // arrivals at an open charger
      undocked: number({ min: 0, max: 1000 }, 0), // departures from one
      returns: number({ min: 0, max: 1000 }, 0),  // arrivals after the first
      parted: number({ min: 0, max: 1000 }, 0),   // departures after a return
      station: device(), // the charger last docked at
      best: number({ min: 0, max: 100 }, 0),      // the best level last surveyed
      cell: number({ min: 0, max: 100 }, 0),      // the battery when last checked
      shielded: number({ min: 0, max: 1 }, 0),
      ward: device(), // the warden a charger advertised
    },
    neighborhood: { beam: number({ min: 0, max: 1 }, 0) }, // advertised nowhere: no class reads it
  },
});

const dock = charger.near.where(charger.state.neighborhood.open.atLeast(1));
// A pack's arrivals after its first count as returns, and its departures after a return as partings: each arm is an
// event of its own, which the root replays (docs/rules.md).
pack.onEnter(dock, (self, station) => guards()
  .when(self.state.local.docked.atMost(0), [self.state.local.docked.add(1), self.state.local.station.set(station.id)])
  .when(all(self.state.local.docked.atMost(999), self.state.local.returns.atMost(999)),
    [self.state.local.docked.add(1), self.state.local.station.set(station.id), self.state.local.returns.add(1)]));
pack.onLeave(dock, self => guards()
  .when(all(self.state.local.returns.atMost(0), self.state.local.undocked.atMost(999)), self.state.local.undocked.add(1))
  .when(all(self.state.local.undocked.atMost(999), self.state.local.parted.atMost(999)),
    [self.state.local.undocked.add(1), self.state.local.parted.add(1)]));

pack.every(seconds(1), pack.state.local.charge.subtractClamped(1)).precondition(pack.state.local.charge.atLeast(1));
const near = charger.near.where(charger.state.neighborhood.open.atLeast(1));
pack.every(seconds(1), pack.state.local.charge.addClamped(10)).precondition(all(near, pack.state.local.charge.atMost(990)));
pack.every(seconds(1), [pack.state.local.charge.subtract(5), pack.state.neighborhood.beam.set(1), pack.state.local.shots.add(1)])
  .precondition(all(pack.physical.trigger.atLeast(1), pack.state.local.charge.atLeast(5)));
pack.every(seconds(1), pack.state.neighborhood.beam.set(0))
  .precondition(all(pack.physical.trigger.atMost(0), pack.state.neighborhood.beam.atLeast(1)));

const plug = charger.far.where(charger.state.neighborhood.open.atLeast(1));
pack.on("draw", pack.state.local.charge.add(plug.state.level))
  .precondition(all(plug, plug.state.level.heardWithin(seconds(10)), pack.state.local.charge.atMost(900)));

const level = charger.far.max(charger.state.neighborhood.level);
pack.on("survey", pack.state.local.best.set(level)).precondition(all(level.atLeast(1), level.heardWithin(seconds(10))));

pack.on("watch", pack.state.local.ward.set(plug.state.warden)).precondition(all(plug, pack.state.local.ward.absent()));

pack.on("check", pack.state.local.cell.set(pack.physical.battery)).precondition(pack.state.local.cell.atMost(100));
pack.on(storm, pack.state.local.shielded.set(1))
  .precondition(all(pack.physical.battery.atLeast(20), pack.state.local.shielded.atMost(0)));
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
  invariants: [invariant("charge in play stays under 5,000", total(pack.state.local.charge).atMost(5000))] });
