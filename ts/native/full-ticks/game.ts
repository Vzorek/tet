import { definePackage, DeviceClass, object, local, physical, all, sequence, seconds } from "../authoring.js";

// Ticks under remoteReconciliation "always" (tet/docs/neighborhood-interactions.md#remote-reconciliation): each firing
// is its own operation, and one the root refuses at commit does nothing. A pack drains a charge a second and, while its
// trigger is held, fires a shot for five; the base's organizer may empty a pack's charge from the root.
export const base = new DeviceClass("base", { state: object({ round: local.number({ min: 0, max: 1 }, 0) }) },
  { singleton: true });

export const pack = new DeviceClass("pack", {
  physical: object({ trigger: physical.Flag() }),
  state: object({
    charge: local.number({ min: 0, max: 1000 }, 60),
    shots: local.number({ min: 0, max: 100_000 }, 0),
  }),
});

pack.registerEvent("empty", pack.state.charge.atLeast(1), pack.state.charge.set(0), pack.state.charge.set(0));
pack.tick("drain", seconds(1), pack.state.charge.atLeast(1), pack.state.charge.subtract(1));
pack.tick("fire", seconds(1), all(pack.physical.trigger.atLeast(1), pack.state.charge.atLeast(5)),
  sequence(pack.state.charge.subtract(5), pack.state.shots.add(1)));

export default definePackage({ classes: [base, pack], root: "full", remoteReconciliation: "always",
  adapters: { base: { generic: "./base-generic.ts" }, pack: { generic: "./pack-generic.ts" } } });
