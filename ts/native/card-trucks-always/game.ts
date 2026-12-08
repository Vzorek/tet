import { definePackage, DeviceClass, object, local, neighborhood, event, neighbor, present, sequence, due, seconds }
  from "../authoring.js";

// The card trucks under remoteReconciliation "always" (tet/docs/guests.md#guests-under-always): the box's onEnter and
// onLeave are its own Bayou events, which the root replays and may refuse; the truck's events are final on the card,
// never corrected. No trades: a transaction needs "never". The run may be paused.
export const office = new DeviceClass("office", {
  state: object({ shifts: local.number({ min: 0, max: 255 }, 0) }),
}, { singleton: true });
export const shift = office.timelineEvent("shift", { n: event.u32(0, 255) });
office.registerEvent("shift", office.state.shifts.atMost(254),
  sequence(office.state.shifts.add(1), shift.push({ n: office.state.shifts })));

// A box docks two trucks at most; a dock it refuses does nothing, as a refused encounter does under "always".
export const box = new DeviceClass("box", {
  state: object({
    served: local.number({ min: 0, max: 1000000 }, 0),
    docked: local.number({ min: 0, max: 2 }, 0),
    undocked: local.number({ min: 0, max: 1000000 }, 0),
    seen: neighborhood.number({ min: 0, max: 20 }, 0), // the cargo of the last truck that entered, which a truck reads
    docks: local.ring(4, { max: 20 }), // the cargo of the last four trucks that entered
    leaves: local.stack(4, { max: 20 }), // the cargo of the first four trucks that left
  }),
});
box.registerEvent("serve", box.state.served.atLeast(0), box.state.served.add(1), box.state.served.add(1));

export const truck = new DeviceClass("truck", {
  state: object({
    cargo: neighborhood.number({ min: 0, max: 20 }, 0), // its host box reads it
    delivered: local.number({ min: 0, max: 1000000 }, 0),
    inspections: local.number({ min: 0, max: 1000000 }, 0),
    shifts: local.number({ min: 0, max: 255 }, 0),
    last: local.number({ min: 0, max: 255 }, 0),
    rests: local.number({ min: 0, max: 255 }, 0),
    visits: local.number({ min: 0, max: 255 }, 0),
    watched: local.number({ min: 0, max: 20 }, 0), // its box's seen at its last inspection
  }),
}, { guest: { hosts: ["box"] } });
box.provisions(truck);

const load = event.capture({ amount: event.u32(1, 5), box: event.device() });
truck.registerEvent("load", load, truck.state.cargo.atLeast(0), truck.state.cargo.add(load.amount));
const unload = event.capture({ amount: event.u32(1, 5), box: event.device() });
truck.registerEvent("unload", unload, truck.state.cargo.atLeast(unload.amount),
  sequence(truck.state.cargo.subtract(unload.amount), truck.state.delivered.add(unload.amount)));
truck.registerEvent("visit", truck.state.visits.atMost(254), truck.state.visits.add(1));
const host = neighbor(box);
truck.registerEvent("inspect", host, present(host),
  sequence(truck.state.inspections.add(1), truck.state.watched.set(host.state.seen)));
truck.registerEvent("rest", due(), truck.state.rests.add(1));
truck.on(shift, truck.state.shifts.atMost(254),
  sequence(truck.state.shifts.add(1), truck.state.last.set(shift.data.n), truck.schedule("rest", seconds(60))));

const guest = neighbor(truck);
box.onEnter("dock", guest, box.state.docked.atMost(1),
  sequence(box.state.docked.add(1), box.state.seen.set(guest.state.cargo), box.state.docks.append(guest.state.cargo)));
box.onLeave("undock", guest, box.state.undocked.atMost(999999),
  sequence(box.state.undocked.add(1), box.state.seen.set(guest.state.cargo), box.state.leaves.append(guest.state.cargo)));

export default definePackage({
  root: "full",
  remoteReconciliation: "always",
  allowPause: true,
  pausedEvents: "discard",
  classes: [office, box, truck],
  adapters: {
    office: { laptop: "../card-trucks/office-laptop.ts" },
    box: { reader: "../card-trucks/box-reader.ts" }, truck: { reader: "./truck-reader.ts" },
  },
});
