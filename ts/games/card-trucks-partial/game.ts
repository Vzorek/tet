import { definePackage, deviceClass, local, event, transaction, guards } from "../authoring.js";

// The card trucks under a partial root (tet/docs/guests.md): a truck's unload sends a request to the office, which the
// visited box's outbox carries as its own. A box that has served reports each truck that docks. A truck buys wares
// from the box it visits.
export const office = deviceClass({
  name: "office", singleton: true,
  state: {
    delivered: local.number({ min: 0, max: 1000000 }, 0),
    docked: local.number({ min: 0, max: 1000000 }, 0),
  },
});

export const delivered = office.request("delivered", { amount: event.u32(1, 5) });
office.on(delivered, office.state.delivered.add(delivered.data.amount));
export const docked = office.request("docked", { n: event.u32(1, 9) });
office.on(docked, office.state.docked.add(docked.data.n));

export const box = deviceClass({
  name: "box",
  state: {
    served: local.number({ min: 0, max: 1000000 }, 0),
    wares: local.number({ min: 0, max: 1000 }, 5),
  },
});
box.on("serve", box.state.served.add(1)).precondition(box.state.served.atLeast(0));

export const truck = deviceClass({
  name: "truck", guest: true,
  state: {
    cargo: local.number({ min: 0, max: 20 }, 0),
    delivered: local.number({ min: 0, max: 1000000 }, 0),
    inspections: local.number({ min: 0, max: 1000000 }, 0),
    wares: local.number({ min: 0, max: 20 }, 0),
    visits: local.GCounter(),
  },
});
box.provisions(truck);

const load = truck.input("load", { amount: event.u32(1, 5), box: event.device() });
truck.on(load, truck.state.cargo.add(load.amount)).precondition(truck.state.cargo.atLeast(0));

const unload = truck.input("unload", { amount: event.u32(1, 5), box: event.device() });
truck.on(unload, [
  truck.state.cargo.subtract(unload.amount), truck.state.delivered.add(unload.amount),
  delivered.send({ amount: unload.amount })])
  .precondition(truck.state.cargo.atLeast(unload.amount));

truck.on("visit", truck.state.visits.add(1));
truck.on("inspect", truck.state.inspections.add(1)).precondition(truck.state.inspections.atLeast(0));
export const buy = transaction("buy", { initiator: truck, responder: box, onPart: "loss" });
buy.move(box.state.wares, truck.state.wares, 1);
box.onEnter(truck, self => guards().when(self.state.served.atLeast(1), docked.send({ n: 1 })));
const seller = box.far;
truck.on("buy", buy.start(seller)).precondition(seller);

export default definePackage({
  root: "partial",
  classes: [office, box, truck],
  adapters: { box: { reader: "../card-trucks/box-reader.ts" }, truck: { reader: "../card-trucks/truck-reader.ts" } },
});
