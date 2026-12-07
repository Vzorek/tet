import { definePackage, DeviceClass, object, local, event, sequence } from "../authoring.js";

// A box is a resident with an NFC reader. It counts the trucks it served.
export const box = new DeviceClass("box", {
  state: object({ served: local.number({ min: 0, max: 1000000 }, 0) }),
});
const serve = box.state.served.add(1);
box.registerEvent("serve", box.state.served.atLeast(0), serve, serve);

// A truck is a guest, a card carried between boxes: the box it visits runs it, against the state on the card.
export const truck = new DeviceClass("truck", {
  state: object({
    cargo: local.number({ min: 0, max: 20 }, 0),
    delivered: local.number({ min: 0, max: 1000000 }, 0),
    inspections: local.number({ min: 0, max: 1000000 }, 0),
    visits: local.GCounter(),
  }),
}, { guest: { hosts: ["box"], stateOnly: ["inspect"] } });

// A card that no setup row names becomes a truck at the first box it visits.
box.provisions(truck);

// Cargo moves between boxes; the host box records which box, by its id, and how much.
const load = event.capture({ amount: event.u32(1, 5), box: event.device() });
const loaded = truck.state.cargo.add(load.amount);
truck.registerEvent("load", load, truck.state.cargo.atLeast(0), loaded, loaded);

const unload = event.capture({ amount: event.u32(1, 5), box: event.device() });
const unloaded = sequence(truck.state.cargo.subtract(unload.amount), truck.state.delivered.add(unload.amount));
truck.registerEvent("unload", unload, truck.state.cargo.atLeast(unload.amount), unloaded, unloaded);

// A monotonic contribution: it stays in the card's ring until the root confirms it.
truck.registerEvent("visit", truck.state.visits.add(1));

// Plain state that needs no recovered report: kept in the card's state slots only.
const inspected = truck.state.inspections.add(1);
truck.registerEvent("inspect", truck.state.inspections.atLeast(0), inspected, inspected);

export default definePackage({
  root: "full",
  // Card visits reach the root as reports in the host's history, which replays whole events.
  remoteReconciliation: "always",
  classes: [box, truck],
  adapters: { box: { reader: "./box-reader.ts" }, truck: { reader: "./truck-reader.ts" } },
});
