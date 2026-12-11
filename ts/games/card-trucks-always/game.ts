import { definePackage, deviceClass, local, neighborhood, event, seconds, guards, all, absent }
  from "../authoring.js";

// The card trucks under remoteReconciliation "always" (docs/cards.md): the box's onEnter and
// onLeave are its own Bayou events, which the root replays and may refuse; the truck's events are final on the card,
// never corrected. No trades: a transaction needs "never". The run may be paused.
export const office = deviceClass({
  name: "office", singleton: true,
  state: { shifts: local.number({ min: 0, max: 255 }, 0) },
});
export const shift = office.timelineEvent("shift", { n: event.u32(0, 255) });
office.on("shift", [office.state.shifts.add(1), shift.send({ n: office.state.shifts })])
  .precondition(office.state.shifts.atMost(254));

// A box docks two trucks at most; a dock it refuses does nothing, as a refused encounter does under "always".
export const box = deviceClass({
  name: "box",
  state: {
    served: local.number({ min: 0, max: 1000000 }, 0),
    docked: local.number({ min: 0, max: 2 }, 0),
    undocked: local.number({ min: 0, max: 1000000 }, 0),
    seen: neighborhood.number({ min: 0, max: 20 }, 0), // the cargo of the last truck that entered, which a truck reads
    docks: local.ring(4, { max: 20 }), // the cargo of the last four trucks that entered
    leaves: local.stack(4, { max: 20 }), // the box's undocked count as each of the first four trucks left
  },
});
box.on("serve", box.state.served.add(1)).precondition(box.state.served.atLeast(0), box.state.served.add(1));

export const truck = deviceClass({
  name: "truck", guest: true,
  state: {
    cargo: neighborhood.number({ min: 0, max: 20 }, 0), // its host box reads it
    delivered: local.number({ min: 0, max: 1000000 }, 0),
    inspections: local.number({ min: 0, max: 1000000 }, 0),
    shifts: local.number({ min: 0, max: 255 }, 0),
    last: local.number({ min: 0, max: 255 }, 0),
    rests: local.number({ min: 0, max: 255 }, 0),
    visits: local.number({ min: 0, max: 255 }, 0),
    watched: local.number({ min: 0, max: 20 }, 0), // its box's seen at its last inspection
  },
});
box.provisions(truck);

// The truck on its reader is a neighbor: the box weighs it, when laden, and counts it.
const laden = truck.touch.where(truck.state.cargo.atLeast(1));
box.on("weigh", box.state.served.set(laden.state.cargo)).precondition(laden, box.state.served.set(laden.state.cargo));
box.on("count", box.state.served.set(truck.near.count())).precondition(box.state.served.atLeast(0), box.state.served.add(0));
box.on("empty", box.state.served.set(100)).precondition(absent(truck.far), box.state.served.set(100));

const load = truck.input("load", { amount: event.u32(1, 5), box: event.device() });
truck.on(load, truck.state.cargo.add(load.amount)).precondition(truck.state.cargo.atLeast(0));
const unload = truck.input("unload", { amount: event.u32(1, 5), box: event.device() });
truck.on(unload, [truck.state.cargo.subtract(unload.amount), truck.state.delivered.add(unload.amount)])
  .precondition(truck.state.cargo.atLeast(unload.amount));
truck.on("visit", truck.state.visits.add(1)).precondition(truck.state.visits.atMost(254));
const host = box.touch;
truck.on("inspect", [truck.state.inspections.add(1), truck.state.watched.set(host.state.seen)]).precondition(host);
const rest = truck.timer("rest");
truck.on(rest, truck.state.rests.add(1));
truck.on(shift, [truck.state.shifts.add(1), truck.state.last.set(shift.data.n), rest.start(seconds(60))])
  .precondition(truck.state.shifts.atMost(254));

box.onEnter(truck, (self, guest) => guards().when(self.state.docked.atMost(1),
  [self.state.docked.add(truck.touch.count()), self.state.seen.set(guest.state.cargo), self.state.docks.append(guest.state.cargo)]));
box.onLeave(truck, self => guards().when(all(self.state.undocked.atMost(999999), truck.touch.count().is(0)),
  [self.state.undocked.add(1), self.state.leaves.append(self.state.undocked)]));

export default definePackage({
  root: "full",
  remoteReconciliation: "always",
  allowPause: true,
  pausedEvents: "discard",
  classes: [office, box, truck],
  deviceTypes: { reader: { hosts: ["nfc"] } },
  adapters: {
    office: { laptop: "../card-trucks/office-laptop.ts" },
    box: { reader: "../card-trucks/box-reader.ts" }, truck: { reader: "./truck-reader.ts" },
  },
});
