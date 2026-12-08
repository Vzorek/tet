import {
  definePackage, DeviceClass, object, local, neighborhood, event, neighbor, present, all, sequence, due, seconds,
  transaction,
} from "../authoring.js";

// The office is the root's class: under a full root it keeps the views of every device, the trucks' too. The
// organizer's "shift" pushes a timeline event, which a truck applies at its next visit.
export const office = new DeviceClass("office", {
  state: object({ shifts: local.number({ min: 0, max: 255 }, 0) }),
}, { singleton: true });
export const shift = office.timelineEvent("shift", { n: event.u32(0, 255) });
office.registerEvent("shift", office.state.shifts.atMost(254),
  sequence(office.state.shifts.add(1), shift.push({ n: office.state.shifts })));

// A box is a resident with an NFC reader. It counts the trucks it served, and the visits that entered and left it.
export const box = new DeviceClass("box", {
  state: object({
    served: local.number({ min: 0, max: 1000000 }, 0),
    docked: local.number({ min: 0, max: 1000000 }, 0),
    undocked: local.number({ min: 0, max: 1000000 }, 0),
    seen: neighborhood.number({ min: 0, max: 20 }, 0), // the cargo of the last truck that entered, which a truck reads
    wares: local.number({ min: 0, max: 1000 }, 5),
  }),
});
box.registerEvent("serve", box.state.served.atLeast(0), box.state.served.add(1));

// A truck is a guest, a card carried between boxes: the box it visits runs it, against the state on the card.
export const truck = new DeviceClass("truck", {
  state: object({
    cargo: neighborhood.number({ min: 0, max: 20 }, 0), // its host box reads it
    delivered: local.number({ min: 0, max: 1000000 }, 0),
    inspections: local.number({ min: 0, max: 1000000 }, 0),
    shifts: local.number({ min: 0, max: 255 }, 0),
    last: local.number({ min: 0, max: 255 }, 0), // the last shift's number
    rests: local.number({ min: 0, max: 255 }, 0),
    arrivals: local.number({ min: 0, max: 255 }, 0),
    wares: local.number({ min: 0, max: 20 }, 0),
    watched: local.number({ min: 0, max: 20 }, 0), // the cargo of the truck before it at the box it last arrived at
    visits: local.GCounter(),
  }),
}, { guest: { hosts: ["box"] } });

// A card that no setup row names becomes a truck at the first box it visits.
box.provisions(truck);

// Cargo moves between boxes; the host box records which box, by its id, and how much.
const load = event.capture({ amount: event.u32(1, 5), box: event.device() });
truck.registerEvent("load", load, truck.state.cargo.atLeast(0), truck.state.cargo.add(load.amount));

const unload = event.capture({ amount: event.u32(1, 5), box: event.device() });
truck.registerEvent("unload", unload, truck.state.cargo.atLeast(unload.amount),
  sequence(truck.state.cargo.subtract(unload.amount), truck.state.delivered.add(unload.amount)));

truck.registerEvent("visit", truck.state.visits.add(1));
truck.registerEvent("inspect", truck.state.inspections.atLeast(0), truck.state.inspections.add(1));

// A visit enters each side's neighborhood: the truck counts its arrivals and reads the cargo the box saw last, the box
// counts its trucks and their cargo; the box counts them leaving when its reader empties, and the cargo they leave
// with. A truck applies the shifts it missed, each scheduling a rest from its own game time, which a card never
// reaches: the pending time shows when the last shift applied.
const host = neighbor(box);
truck.onEnter("arrive", host, truck.state.arrivals.atMost(254),
  sequence(truck.state.arrivals.add(1), truck.state.watched.set(host.state.seen)));
const guest = neighbor(truck);
// Wares change hands within a visit, each trade whole (tet/docs/guests.md): a box takes a ware from each truck that docks,
// and a truck buys one from the box it visits.
export const trade = transaction("trade", { initiator: box, responder: truck, onPart: "loss" });
trade.move(truck.state.wares, box.state.wares, 1);
trade.respond(truck.state.cargo.atMost(10)); // A laden truck keeps its wares.
export const buy = transaction("buy", { initiator: truck, responder: box, onPart: "loss" });
buy.move(box.state.wares, truck.state.wares, 1);
const seller = neighbor(box);
truck.registerEvent("buy", seller, present(seller), buy.start(seller));
box.onEnter("dock", guest, all(present(guest), box.state.docked.atMost(999999)),
  sequence(box.state.docked.add(1), box.state.seen.set(guest.state.cargo), trade.start(guest)));
box.onLeave("undock", guest, box.state.undocked.atMost(999999),
  sequence(box.state.undocked.add(1), box.state.seen.set(guest.state.cargo)));
truck.registerEvent("rest", due(), truck.state.rests.add(1));
truck.on(shift, truck.state.shifts.atMost(254),
  sequence(truck.state.shifts.add(1), truck.state.last.set(shift.data.n), truck.schedule("rest", seconds(60))));

export default definePackage({
  root: "full",
  classes: [office, box, truck],
  adapters: {
    office: { laptop: "./office-laptop.ts" }, box: { reader: "./box-reader.ts" }, truck: { reader: "./truck-reader.ts" },
  },
});
