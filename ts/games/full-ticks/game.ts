import { definePackage, deviceClass, physical, all, seconds, device, number } from "../authoring.js";

// Ticks under remoteReconciliation "always" (docs/state.md): each firing
// is its own operation, and one the root refuses at commit does nothing. While its trigger is held a pack fires a shot a
// second for five charges; the base's organizer may empty a pack's charge from the root. A pack also docks at a charger
// that comes near and undocks when it goes, noting each one's device id: the encounter events of a
// game that runs as a `FullRun`, whose neighbor ids must come through whole.
export const base = deviceClass({ name: "base", singleton: true, state: { local: { round: number({ min: 0, max: 1 }, 0) } } });

export const charger = deviceClass({
  name: "charger",
  state: { neighborhood: { open: number({ min: 0, max: 1 }, 1) } },
});

export const pack = deviceClass({
  name: "pack",
  physical: { trigger: physical.Flag() },
  state: { local: {
    charge: number({ min: 0, max: 1000 }, 60),
    shots: number({ min: 0, max: 100_000 }, 0),
    station: device(), // the charger it last docked at
    left: device(),    // the charger it last left
  } },
});

pack.on("empty", pack.state.local.charge.set(0)).precondition(pack.state.local.charge.atLeast(1), pack.state.local.charge.set(0));
pack.every(seconds(1), [pack.state.local.charge.subtract(5), pack.state.local.shots.add(1)])
  .precondition(all(pack.physical.trigger.atLeast(1), pack.state.local.charge.atLeast(5)));

const dock = charger.near.where(charger.state.neighborhood.open.atLeast(1));
pack.onEnter(dock, (self, station) => self.state.local.station.set(station.id));
pack.onLeave(dock, (self, station) => self.state.local.left.set(station.id));

export default definePackage({ classes: [base, charger, pack], root: "full", remoteReconciliation: "always",
  adapters: {
    base: { generic: "./base-generic.ts" },
    charger: { generic: "./charger-generic.ts" },
    pack: { generic: "./pack-generic.ts" },
  } });
