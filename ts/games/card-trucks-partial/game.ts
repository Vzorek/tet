import { definePackage, deviceClass, event, transaction, guards, all, absent, seconds, number, Sum, defineGame } from "../authoring.js";

// The card trucks under a partial root (docs/cards.md): a truck's unload sends a request to the office, which the
// visited box's outbox carries as its own. A box that has served reports each truck that docks. A truck buys wares
// from the box it visits, or haggles: the same trade, each side changing its own fields. A box that has served thrice
// takes a truck's cargo for a ware.
export const game = defineGame({
  state: { local: {
    delivered: number({ min: 0, max: 1000000 }, 0),
    docked: number({ min: 0, max: 1000000 }, 0),
  } },
});

export const delivered = game.request("delivered", { amount: event.u32(1, 5) });
game.on(delivered, game.state.local.delivered.add(delivered.data.amount));
export const docked = game.request("docked", { n: event.u32(1, 9) });
game.on(docked, game.state.local.docked.add(docked.data.n));

export const box = deviceClass({
  name: "box",
  state: { local: {
    served: number({ min: 0, max: 1000000 }, 0),
    wares: number({ min: 0, max: 1000 }, 5),
  } },
});
box.on("serve", box.state.local.served.add(1)).precondition(box.state.local.served.atLeast(0));

export const truck = deviceClass({
  name: "truck", guest: true,
  state: {
    local: {
      delivered: number({ min: 0, max: 1000000 }, 0),
      inspections: number({ min: 0, max: 1000000 }, 0),
      wares: number({ min: 0, max: 20 }, 0),
      visits: Sum(),
    },
    neighborhood: { cargo: number({ min: 0, max: 20 }, 0) },
  },
});
box.provisions(truck);

// The truck on its reader is a neighbor: the box weighs it, when laden, and counts it.
const laden = truck.touch.where(truck.state.neighborhood.cargo.atLeast(1));
box.on("weigh", box.state.local.served.set(laden.state.cargo)).precondition(laden);
box.on("count", box.state.local.served.set(truck.near.count()));
box.on("empty", box.state.local.served.set(100)).precondition(absent(truck.far));
box.every(seconds(1), box.state.local.served.add(truck.far.max(truck.state.neighborhood.cargo)))
  .precondition(all(truck.near, box.state.local.served.atLeast(100)));

const load = truck.input("load", { amount: event.u32(1, 5), box: event.device() });
truck.on(load, truck.state.neighborhood.cargo.add(load.amount)).precondition(truck.state.neighborhood.cargo.atLeast(0));

const unload = truck.input("unload", { amount: event.u32(1, 5), box: event.device() });
truck.on(unload, [
  truck.state.neighborhood.cargo.subtract(unload.amount), truck.state.local.delivered.add(unload.amount),
  delivered.send({ amount: unload.amount })])
  .precondition(truck.state.neighborhood.cargo.atLeast(unload.amount));

truck.on("visit", truck.state.local.visits.add(1));
truck.on("inspect", truck.state.local.inspections.add(1)).precondition(truck.state.local.inspections.atLeast(0));
box.onEnter(truck, self => guards()
  .when(self.state.local.served.atLeast(3), transaction({ onPart: "loss" })
    .request(self.state.local.wares.subtract(1))
    .response(truck.state.neighborhood.cargo.subtract(1))
    .error(self.state.local.served.add(1)))
  .when(self.state.local.served.atLeast(1), docked.send({ n: 1 })));
truck.on("buy", transaction({ onPart: "loss" }).move(box.state.local.wares, truck.state.local.wares, 1)).precondition(box.touch);
truck.on("haggle", transaction({ onPart: "loss" })
  .request([truck.state.neighborhood.cargo.subtract(1), truck.state.local.wares.add(1)])
  .response(box.state.local.wares.subtract(1))
  .error(truck.state.local.inspections.add(1))).precondition(box.touch);

export default definePackage({
  root: "partial",
  classes: [box, truck],
  deviceTypes: { reader: { hosts: ["nfc"] } },
  adapters: { box: { reader: "../card-trucks/box-reader.ts" }, truck: { reader: "./truck-reader.ts" } },
});
