import {
  definePackage, deviceClass, local, neighborhood, event, all, absent, guards, seconds,
  transaction,
} from "../authoring.js";

// The office is the root's class: under a full root it keeps the views of every device, the trucks' too. The
// organizer's "shift" pushes a timeline event, which a truck applies at its next visit.
export const office = deviceClass({
  name: "office", singleton: true,
  state: { shifts: local.number({ min: 0, max: 255 }, 0) },
});
export const shift = office.timelineEvent("shift", { n: event.u32(0, 255) });
office.on("shift", [office.state.shifts.add(1), shift.send({ n: office.state.shifts })])
  .precondition(office.state.shifts.atMost(254));

// A box is a resident with an NFC reader. It counts the trucks it served, and the visits that entered and left it.
export const box = deviceClass({
  name: "box",
  state: {
    served: local.number({ min: 0, max: 1000000 }, 0),
    docked: local.number({ min: 0, max: 1000000 }, 0),
    undocked: local.number({ min: 0, max: 1000000 }, 0),
    seen: neighborhood.number({ min: 0, max: 20 }, 0), // the cargo of the last truck that entered, which a truck reads
    laden: local.number({ min: 0, max: 1000 }, 0), // departures of laden trucks
    follows: local.number({ min: 0, max: 1000 }, 0), // trucks that docked after a laden one
    wares: local.number({ min: 0, max: 1000 }, 5),
  },
});
box.on("serve", box.state.served.add(1)).precondition(box.state.served.atLeast(0));

// A truck is a guest, a card carried between boxes: the box it visits runs it, against the state on the card.
export const truck = deviceClass({
  name: "truck", guest: true,
  state: {
    cargo: neighborhood.number({ min: 0, max: 20 }, 0), // its host box reads it
    delivered: local.number({ min: 0, max: 1000000 }, 0),
    inspections: local.number({ min: 0, max: 1000000 }, 0),
    shifts: local.number({ min: 0, max: 255 }, 0),
    last: local.number({ min: 0, max: 255 }, 0), // the last shift's number
    rests: local.number({ min: 0, max: 255 }, 0),
    wares: local.number({ min: 0, max: 20 }, 0),
    watched: local.number({ min: 0, max: 20 }, 0), // its box's seen at its last inspection
    visits: local.GCounter(),
  },
});

// A card that no setup row names becomes a truck at the first box it visits.
box.provisions(truck);

// The truck on its reader is a neighbor: the box weighs it, when laden, and counts it.
const laden = truck.touch.where(truck.state.cargo.atLeast(1));
box.on("weigh", box.state.served.set(laden.state.cargo)).precondition(laden);
box.on("count", box.state.served.set(truck.near.count()));
box.on("empty", box.state.served.set(100)).precondition(absent(truck.far));

// Cargo moves between boxes; the host box records which box, by its id, and how much.
const load = truck.input("load", { amount: event.u32(1, 5), box: event.device() });
truck.on(load, truck.state.cargo.add(load.amount)).precondition(truck.state.cargo.atLeast(0));

const unload = truck.input("unload", { amount: event.u32(1, 5), box: event.device() });
truck.on(unload, [truck.state.cargo.subtract(unload.amount), truck.state.delivered.add(unload.amount)])
  .precondition(truck.state.cargo.atLeast(unload.amount));

truck.on("visit", truck.state.visits.add(1));
// An inspection reads the cargo its box saw last.
const host = box.touch;
truck.on("inspect", [truck.state.inspections.add(1), truck.state.watched.set(host.state.seen)]).precondition(host);

// The box owns a visit: it counts its trucks as they dock and leave, and notes the cargo of each that docks (its
// onLeave sees only the truck's id). A truck applies the shifts it missed, each scheduling a rest that a card never
// reaches: the pending time shows when the last shift applied.
// Wares change hands within a visit, each trade whole (docs/cards.md): a box takes up to two wares from each truck
// that docks, as many as it has, and a truck buys one from the box it visits.
// A laden truck keeps its wares; one with none refuses rather than give none.
const trade = transaction({ onPart: "loss" })
  .moveUpTo(truck.state.wares, box.state.wares, 2)
  .response(all(truck.state.cargo.atMost(10), truck.state.wares.atLeast(1)), []);
truck.on("buy", transaction({ onPart: "loss" }).move(box.state.wares, truck.state.wares, 1)).precondition(box.touch);
// A truck that enters with more than 10 cargo is laden. The box counts its departures, which see only the truck's id,
// by seen, the cargo of the last truck that entered; and the trucks that dock after a laden one. Each arm is an event
// of its own, which the root replays.
box.onEnter(truck, (self, guest) => guards()
  .when(all(self.state.docked.atMost(999999), self.state.seen.atMost(10)),
    [self.state.docked.add(1), self.state.seen.set(guest.state.cargo), trade])
  .when(all(self.state.docked.atMost(999999), self.state.follows.atMost(999)),
    [self.state.docked.add(1), self.state.follows.add(1), self.state.seen.set(guest.state.cargo),
      trade]));
box.onLeave(truck, self => guards()
  .when(all(self.state.undocked.atMost(999999), self.state.seen.atMost(10)), self.state.undocked.add(1))
  .when(all(self.state.undocked.atMost(999999), self.state.laden.atMost(999)),
    [self.state.undocked.add(1), self.state.laden.add(1)]));
const rest = truck.timer("rest");
truck.on(rest, truck.state.rests.add(1));
truck.on(shift, [truck.state.shifts.add(1), truck.state.last.set(shift.data.n), rest.start(seconds(60))])
  .precondition(truck.state.shifts.atMost(254));

export default definePackage({
  root: "full",
  classes: [office, box, truck],
  deviceTypes: { reader: { hosts: ["nfc"] } },
  adapters: {
    office: { laptop: "./office-laptop.ts" }, box: { reader: "./box-reader.ts" }, truck: { reader: "./truck-reader.ts" },
  },
});
