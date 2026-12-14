import {
  definePackage, least, deviceClass, event, all, absent, guards, seconds, transaction, number, Sum, defineGame,
} from "../../../ts/games/authoring.js";

// The office is the root's class: under a full root it keeps the views of every device, the trucks' too. The
// organizer's "shift" pushes a timeline event, which a truck applies at its next visit.
export const game = defineGame({ state: { local: { shifts: number({ min: 0, max: 255 }, 0) } } });
export const shift = game.timelineEvent("shift", { n: event.u32(0, 255) });
game.on("shift", [game.state.local.shifts.add(1), shift.send({ n: game.state.local.shifts })])
  .precondition(game.state.local.shifts.atMost(254));

// A box is a resident with an NFC reader. It counts the trucks it served, and the visits that entered and left it.
export const box = deviceClass({
  name: "box",
  state: {
    local: {
      served: number({ min: 0, max: 1000000 }, 0),
      docked: number({ min: 0, max: 1000000 }, 0),
      undocked: number({ min: 0, max: 1000000 }, 0),
      laden: number({ min: 0, max: 1000 }, 0), // departures of laden trucks
      follows: number({ min: 0, max: 1000 }, 0), // trucks that docked after a laden one
      wares: number({ min: 0, max: 1000 }, 5),
    },
    neighborhood: {
      seen: number({ min: 0, max: 20 }, 0), // the cargo of the last truck that entered, which a truck reads
    },
  },
});
box.on("serve", box.state.local.served.add(1)).precondition(box.state.local.served.atLeast(0));

// A truck is a guest, a card carried between boxes: the box it visits runs it, against the state on the card.
export const truck = deviceClass({
  name: "truck", guest: true,
  state: {
    local: {
      delivered: number({ min: 0, max: 1000000 }, 0),
      inspections: number({ min: 0, max: 1000000 }, 0),
      shifts: number({ min: 0, max: 255 }, 0),
      last: number({ min: 0, max: 255 }, 0), // the last shift's number
      rests: number({ min: 0, max: 255 }, 0),
      wares: number({ min: 0, max: 20 }, 0),
      watched: number({ min: 0, max: 20 }, 0), // its box's seen at its last inspection
      visits: Sum(),
    },
    neighborhood: { cargo: number({ min: 0, max: 20 }, 0) }, // its host box reads it
  },
});

// A card that no setup row names becomes a truck at the first box it visits.
box.provisions(truck);

// The truck on its reader is a neighbor: the box weighs it, when laden, and counts it.
const laden = truck.touch.where(truck.state.neighborhood.cargo.atLeast(1));
box.on("weigh", box.state.local.served.set(laden.state.cargo)).precondition(laden);
box.on("count", box.state.local.served.set(truck.near.count()));
box.on("empty", box.state.local.served.set(100)).precondition(absent(truck.far));

// Cargo moves between boxes; the host box records which box, by its id, and how much.
const load = truck.input("load", { amount: event.u32(1, 5), box: event.device() });
truck.on(load, truck.state.neighborhood.cargo.add(load.amount)).precondition(truck.state.neighborhood.cargo.atLeast(0));

const unload = truck.input("unload", { amount: event.u32(1, 5), box: event.device() });
truck.on(unload, [truck.state.neighborhood.cargo.subtract(unload.amount), truck.state.local.delivered.add(unload.amount)])
  .precondition(truck.state.neighborhood.cargo.atLeast(unload.amount));

truck.on("visit", truck.state.local.visits.add(1));
// An inspection reads the cargo its box saw last.
const host = box.touch;
truck.on("inspect", [truck.state.local.inspections.add(1), truck.state.local.watched.set(host.state.seen)]).precondition(host);

// The box owns a visit: it counts its trucks as they dock and leave, and notes the cargo of each that docks (its
// onLeave sees only the truck's id). A truck applies the shifts it missed, each scheduling a rest that a card never
// reaches: the pending time shows when the last shift applied.
// Wares change hands within a visit, each trade whole (docs/cards.md): a box takes up to two wares from each truck
// that docks, as many as it has, and a truck buys one from the box it visits.
// A laden truck keeps its wares; one with none refuses rather than give none.
// The truck says in its answer how many it gives, the least of its wares and two, and gives them; the box takes them.
const given = least(truck.state.local.wares, 2);
const offered = transaction({ onPart: "assumeFailed", answer: { n: event.u32(0, 2, given) } });
const trade = offered.request(box.state.local.wares.add(offered.answer.n))
  .response(all(truck.state.neighborhood.cargo.atMost(10), truck.state.local.wares.atLeast(1)), truck.state.local.wares.subtract(given));
truck.on("buy", transaction({ onPart: "assumeFailed" })
  .request(truck.state.local.wares.add(1)).response(box.state.local.wares.subtract(1))).precondition(box.touch);
// A truck that enters with more than 10 cargo is laden. The box counts its departures, which see only the truck's id,
// by seen, the cargo of the last truck that entered; and the trucks that dock after a laden one. Each arm is an event
// of its own, which the root replays.
box.onEnter(truck, (self, guest) => guards()
  .when(all(self.state.local.docked.atMost(999999), self.state.neighborhood.seen.atMost(10)),
    [self.state.local.docked.add(1), self.state.neighborhood.seen.set(guest.state.cargo), trade])
  .when(all(self.state.local.docked.atMost(999999), self.state.local.follows.atMost(999)),
    [self.state.local.docked.add(1), self.state.local.follows.add(1), self.state.neighborhood.seen.set(guest.state.cargo),
      trade]));
box.onLeave(truck, self => guards()
  .when(all(self.state.local.undocked.atMost(999999), self.state.neighborhood.seen.atMost(10)), self.state.local.undocked.add(1))
  .when(all(self.state.local.undocked.atMost(999999), self.state.local.laden.atMost(999)),
    [self.state.local.undocked.add(1), self.state.local.laden.add(1)]));
const rest = truck.timer("rest");
truck.on(rest, truck.state.local.rests.add(1));
truck.on(shift, [truck.state.local.shifts.add(1), truck.state.local.last.set(shift.data.n), rest.start(seconds(60))])
  .precondition(truck.state.local.shifts.atMost(254));

export default definePackage({
  root: "full",
  classes: [box, truck],
  deviceTypes: { reader: { hosts: ["nfc"] } },
  adapters: {
    game: { laptop: "./game-laptop.ts" }, box: { reader: "./box-reader.ts" }, truck: { reader: "./truck-reader.ts" },
  },
});
