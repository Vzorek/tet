import { definePackage, DeviceClass, object, local, neighborhood, physical, all, seconds } from "../authoring.js";

// Ticks under remoteReconciliation "always" (tet/docs/neighborhood-interactions.md#remote-reconciliation): each firing
// is its own operation, and one the root refuses at commit does nothing. While its trigger is held a pack fires a shot a
// second for five charges; the base's organizer may empty a pack's charge from the root. A pack also docks at a charger
// that comes near and undocks when it goes, noting each one's device id: the encounter events of a
// game that runs as a `FullRun`, whose neighbor ids must come through whole.
export const base = new DeviceClass("base", { state: object({ round: local.number({ min: 0, max: 1 }, 0) }) },
  { singleton: true });

export const charger = new DeviceClass("charger", {
  state: object({ open: neighborhood.number({ min: 0, max: 1 }, 1) }),
});

export const pack = new DeviceClass("pack", {
  physical: object({ trigger: physical.Flag() }),
  state: object({
    charge: local.number({ min: 0, max: 1000 }, 60),
    shots: local.number({ min: 0, max: 100_000 }, 0),
    station: local.device(), // the charger it last docked at
    left: local.device(),    // the charger it last left
  }),
});

pack.registerEvent("empty", pack.state.charge.atLeast(1), pack.state.charge.set(0), pack.state.charge.set(0));
pack.tick("fire", seconds(1), all(pack.physical.trigger.atLeast(1), pack.state.charge.atLeast(5)),
  [pack.state.charge.subtract(5), pack.state.shots.add(1)]);

const dock = charger.near.where(charger.state.open.atLeast(1));
pack.onEnter(dock, (self, station) => self.state.station.set(station.id));
pack.onLeave(dock, (self, station) => self.state.left.set(station.id));

export default definePackage({ classes: [base, charger, pack], root: "full", remoteReconciliation: "always",
  adapters: {
    base: { generic: "./base-generic.ts" },
    charger: { generic: "./charger-generic.ts" },
    pack: { generic: "./pack-generic.ts" },
  } });
