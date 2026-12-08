import { definePackage, DeviceClass, object, local, event, neighbor, present, sequence, transaction } from "../authoring.js";

// The card trucks under a partial root (tet/docs/guests.md): a truck's unload sends a request to the office, which the
// visited box's outbox carries as its own. A box that has served reports each truck that docks, and an inspected truck
// reports its own arrivals and buys a ware as it arrives. A truck buys wares from the box it visits.
export const office = new DeviceClass("office", {
  state: object({
    arrived: local.number({ min: 0, max: 1000000 }, 0),
    delivered: local.number({ min: 0, max: 1000000 }, 0),
    docked: local.number({ min: 0, max: 1000000 }, 0),
  }),
}, { singleton: true });

const amount = event.capture({ amount: event.u32(1, 5) });
export const delivered = office.request("delivered", amount, office.state.delivered.add(amount.amount));
const trucks = event.capture({ n: event.u32(1, 9) });
export const docked = office.request("docked", trucks, office.state.docked.add(trucks.n));
export const arrived = office.request("arrived", trucks, office.state.arrived.add(trucks.n));

export const box = new DeviceClass("box", {
  state: object({
    served: local.number({ min: 0, max: 1000000 }, 0),
    wares: local.number({ min: 0, max: 1000 }, 5),
  }),
});
box.registerEvent("serve", box.state.served.atLeast(0), box.state.served.add(1));

export const truck = new DeviceClass("truck", {
  state: object({
    cargo: local.number({ min: 0, max: 20 }, 0),
    delivered: local.number({ min: 0, max: 1000000 }, 0),
    inspections: local.number({ min: 0, max: 1000000 }, 0),
    wares: local.number({ min: 0, max: 20 }, 0),
    visits: local.GCounter(),
  }),
}, { guest: { hosts: ["box"] } });
box.provisions(truck);

const load = event.capture({ amount: event.u32(1, 5), box: event.device() });
truck.registerEvent("load", load, truck.state.cargo.atLeast(0), truck.state.cargo.add(load.amount));

const unload = event.capture({ amount: event.u32(1, 5), box: event.device() });
truck.registerEvent("unload", unload, truck.state.cargo.atLeast(unload.amount), sequence(
  truck.state.cargo.subtract(unload.amount), truck.state.delivered.add(unload.amount),
  delivered.send({ amount: unload.amount })));

truck.registerEvent("visit", truck.state.visits.add(1));
truck.registerEvent("inspect", truck.state.inspections.atLeast(0), truck.state.inspections.add(1));
export const buy = transaction("buy", { initiator: truck, responder: box, onPart: "loss" });
buy.move(box.state.wares, truck.state.wares, 1);
const host = neighbor(box);
truck.onEnter("arrive", host, truck.state.inspections.atLeast(1), sequence(arrived.send({ n: 3 }), buy.start(host)));
box.onEnter("dock", neighbor(truck), box.state.served.atLeast(1), docked.send({ n: 1 }));
const seller = neighbor(box);
truck.registerEvent("buy", seller, present(seller), buy.start(seller));

export default definePackage({
  root: "partial",
  classes: [office, box, truck],
  adapters: { box: { reader: "../card-trucks/box-reader.ts" }, truck: { reader: "../card-trucks/truck-reader.ts" } },
});
