import { definePackage, deviceClass, event, seconds, guards, all, absent, number, ring, stack, defineGame } from "../authoring.js";

// The card trucks under corrections "liveCorrections" (docs/cards.md): the box's onEnter and
// onLeave are its own Bayou events, which the root replays and may refuse; the truck's events are final on the card,
// never corrected. No trades: a transaction needs "pausedCorrectionsOnly". The run may be paused.
export const game = defineGame({ state: { local: { shifts: number({ min: 0, max: 255 }, 0) } } });
export const shift = game.timelineEvent("shift", { n: event.u32(0, 255) });
game.on("shift", [game.state.local.shifts.add(1), shift.send({ n: game.state.local.shifts })])
  .precondition(game.state.local.shifts.atMost(254));

// A box docks two trucks at most; a dock it refuses does nothing, as a refused encounter does under "liveCorrections".
export const box = deviceClass({
  name: "box",
  state: {
    local: {
      served: number({ min: 0, max: 1000000 }, 0),
      docked: number({ min: 0, max: 2 }, 0),
      undocked: number({ min: 0, max: 1000000 }, 0),
      docks: ring(4, { max: 20 }), // the cargo of the last four trucks that entered
      leaves: stack(4, { max: 20 }), // the box's undocked count as each of the first four trucks left
    },
    neighborhood: {
      seen: number({ min: 0, max: 20 }, 0), // the cargo of the last truck that entered, which a truck reads
    },
  },
});
box.on("serve", box.state.local.served.add(1)).precondition(box.state.local.served.atLeast(0), box.state.local.served.add(1));

export const truck = deviceClass({
  name: "truck", guest: true,
  state: {
    local: {
      delivered: number({ min: 0, max: 1000000 }, 0),
      inspections: number({ min: 0, max: 1000000 }, 0),
      shifts: number({ min: 0, max: 255 }, 0),
      last: number({ min: 0, max: 255 }, 0),
      rests: number({ min: 0, max: 255 }, 0),
      visits: number({ min: 0, max: 255 }, 0),
      watched: number({ min: 0, max: 20 }, 0), // its box's seen at its last inspection
    },
    neighborhood: { cargo: number({ min: 0, max: 20 }, 0) }, // its host box reads it
  },
});
box.provisions(truck);

// The truck on its reader is a neighbor: the box weighs it, when laden, and counts it.
const laden = truck.touch.where(truck.state.neighborhood.cargo.atLeast(1));
box.on("weigh", box.state.local.served.set(laden.state.cargo)).precondition(laden, box.state.local.served.set(laden.state.cargo));
box.on("count", box.state.local.served.set(truck.near.count())).precondition(box.state.local.served.atLeast(0), box.state.local.served.add(0));
box.on("empty", box.state.local.served.set(100)).precondition(absent(truck.far), box.state.local.served.set(100));

const load = truck.input("load", { amount: event.u32(1, 5), box: event.device() });
truck.on(load, truck.state.neighborhood.cargo.add(load.amount)).precondition(truck.state.neighborhood.cargo.atLeast(0));
const unload = truck.input("unload", { amount: event.u32(1, 5), box: event.device() });
truck.on(unload, [truck.state.neighborhood.cargo.subtract(unload.amount), truck.state.local.delivered.add(unload.amount)])
  .precondition(truck.state.neighborhood.cargo.atLeast(unload.amount));
truck.on("visit", truck.state.local.visits.add(1)).precondition(truck.state.local.visits.atMost(254));
const host = box.touch;
truck.on("inspect", [truck.state.local.inspections.add(1), truck.state.local.watched.set(host.state.seen)]).precondition(host);
const rest = truck.timer("rest");
truck.on(rest, truck.state.local.rests.add(1));
truck.on(shift, [truck.state.local.shifts.add(1), truck.state.local.last.set(shift.data.n), rest.start(seconds(60))])
  .precondition(truck.state.local.shifts.atMost(254));

box.onEnter(truck, (self, guest) => guards().when(self.state.local.docked.atMost(1),
  [self.state.local.docked.add(truck.touch.count()), self.state.neighborhood.seen.set(guest.state.cargo), self.state.local.docks.append(guest.state.cargo)]));
box.onLeave(truck, self => guards().when(all(self.state.local.undocked.atMost(999999), truck.touch.count().is(0)),
  [self.state.local.undocked.add(1), self.state.local.leaves.append(self.state.local.undocked)]));

export default definePackage({
  root: "full",
  corrections: "liveCorrections",
  allowPause: true,
  pausedEvents: "discard",
  classes: [box, truck],
  deviceTypes: { reader: { hosts: ["nfc"] } },
  adapters: {
    game: { laptop: "../card-trucks/game-laptop.ts" },
    box: { reader: "../card-trucks/box-reader.ts" }, truck: { reader: "./truck-reader.ts" },
  },
});
