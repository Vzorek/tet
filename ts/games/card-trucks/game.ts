import {
  definePackage, least, deviceClass, event, all, absent, guards, seconds, transaction, number, Sum, defineGame,
} from "../authoring.js";

// The office is the root's class: under a full root it keeps the views of every device, the trucks' too. The
// organizer's "shift" pushes a timeline event, which a truck applies at its next visit.
export const game = defineGame({ state: { local: { shifts: number({ min: 0, max: 255 }, 0) } } });
export const shift = game.timelineEvent("shift", { n: event.u32(0, 255) });
game.on("shift", [game.state.local.shifts.add(1), shift.send({ n: game.state.local.shifts })])
  .precondition(game.state.local.shifts.atMost(254));

// A box is a resident with an NFC reader. It counts the trucks it served, and the visits that entered and left it. Its
// stock is its wares, which it loads into the trucks; it keeps no cargo, so the cargo a truck unloads leaves the game,
// and it has room for all of it, counted in `received`.
export const box = deviceClass({
  name: "box",
  state: {
    local: {
      served: number({ min: 0, max: 1000000 }, 0),
      docked: number({ min: 0, max: 1000000 }, 0),
      undocked: number({ min: 0, max: 1000000 }, 0),
      laden: number({ min: 0, max: 1000 }, 0), // departures of laden trucks
      follows: number({ min: 0, max: 1000 }, 0), // trucks that docked after a laden one
      wares: number({ min: 0, max: 1000 }, 4),
      received: number({ min: 0, max: 1000000 }, 0), // the cargo unloaded here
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
      watched: number({ min: 0, max: 20 }, 0), // its box's seen at its last inspection
      visits: Sum(),
    },
    neighborhood: { cargo: number({ min: 0, max: 6 }, 0) }, // its host box reads it
  },
});

// A card that no setup row names becomes a truck at the first box it visits.
box.provisions(truck);

// The truck on its reader is a neighbor: the box weighs it, when laden, and counts it.
const laden = truck.touch.where(truck.state.neighborhood.cargo.atLeast(1));
box.on("weigh", box.state.local.served.set(laden.state.cargo)).precondition(laden);
box.on("count", box.state.local.served.set(truck.near.count()));
box.on("empty", box.state.local.served.set(100)).precondition(absent(truck.far));

// A visit is one transaction, started by the box as the truck docks (docs/cards.md). The truck unloads its whole cargo,
// which counts as delivered, and the box loads as much of its wares as the emptied truck has room for: the least of
// its wares and the cargo's maximum, a number the box offers. The truck answers what it unloaded, which the box
// receives. The visit counts as an inspection, which notes the cargo the box saw last, also when nothing moves: an empty
// truck at an empty box writes 0 both ways, and the transaction still settles.
const { cargo } = truck.state.neighborhood;
const loaded = least(box.state.local.wares, cargo.max);
const visit = () => {
  const t = transaction({
    onPart: "assumeFailed",
    offer: { load: event.u32(0, 6, loaded), seen: box.state.neighborhood.seen },
    answer: { unloaded: cargo },
  });
  return t
    .request([box.state.local.wares.subtract(loaded), box.state.local.received.add(t.answer.unloaded)])
    .response([truck.state.local.delivered.add(cargo), cargo.set(t.offer.load), truck.state.local.visits.add(1),
      truck.state.local.inspections.add(1), truck.state.local.watched.set(t.offer.seen)]);
};

// A truck buys one ware from the box it is on, into its cargo, a trade of its own.
truck.on("buy", transaction({ onPart: "assumeFailed" })
  .request(cargo.add(1)).response(box.state.local.wares.subtract(1))).precondition(box.touch);

// A truck that enters with more than 3 cargo is laden. The box counts its departures, which see only the truck's id, by seen, the cargo of the last truck that entered; and the
// trucks that dock after a laden one. Each arm is an event of its own, which the root replays.
box.onEnter(truck, (self, guest) => guards()
  .when(all(self.state.local.docked.atMost(999999), self.state.neighborhood.seen.atMost(3)),
    [self.state.local.docked.add(1), self.state.neighborhood.seen.set(guest.state.cargo), visit()])
  .when(all(self.state.local.docked.atMost(999999), self.state.local.follows.atMost(999)),
    [self.state.local.docked.add(1), self.state.local.follows.add(1), self.state.neighborhood.seen.set(guest.state.cargo),
      visit()]));
box.onLeave(truck, self => guards()
  .when(all(self.state.local.undocked.atMost(999999), self.state.neighborhood.seen.atMost(3)), self.state.local.undocked.add(1))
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
