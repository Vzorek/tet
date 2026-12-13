import { all, definePackage, deviceClass, physical, run, runtime, seconds, setup, number, oneOf } from "../authoring.js";

/*
 * GhostBuster by its rules (README.md): packs, chargers, ghosts and artefacts. The players win when every artefact is
 * green at the same time, which an organizer who sees them all judges: the game itself keeps no win, and its root has
 * nothing to decide. So it needs only a partial root, and plays the same under a full one.
 *
 * Every device there acts twice a second on the signals it hears. Here a signal is an advertised field, and a rule a
 * tick, which is at least a second: so each rule applies two steps at once. A class's ticks that fall due together run
 * in this order, each on the state the one before left.
 */
const steps = 2;

// The most a field may hold, which the build fixes; what a game uses of it are params.
const most = 60_000;
const mostRate = 1_000;

// A charger: it has no state, and fills a pack at touch (the pack's rule).
export const charger = deviceClass({ name: "charger" });

// A ghost, angry while a button is held. Nothing affects it: that a beam repels it is the players' rule.
export const ghost = deviceClass({
  name: "ghost",
  physical: { button: physical.Flag() },
  state: { neighborhood: { angry: oneOf(["calm", "angry"] as const) } },
});
ghost.every(seconds(1), ghost.state.neighborhood.angry.set("angry"))
  .precondition(all(ghost.physical.button.atLeast(1), ghost.state.neighborhood.angry.is("calm")));
ghost.every(seconds(1), ghost.state.neighborhood.angry.set("calm"))
  .precondition(all(ghost.physical.button.atMost(0), ghost.state.neighborhood.angry.is("angry")));
// Every angry ghost counts. The rules say `close` for an artefact, but tet has no distance between `touch` and `near`.
const angryGhosts = ghost.near.where(ghost.state.neighborhood.angry.is("angry")).count();

// A player's pack.
export const pack = deviceClass({
  name: "pack",
  physical: { button: physical.Flag() },
  params: {
    capacity: runtime.number({ min: 1, max: most }, 360),
    drain: runtime.number({ min: 0, max: mostRate }, 1),
    fireDrain: runtime.number({ min: 0, max: mostRate }, 5),
    haunted: runtime.number({ min: 0, max: mostRate }, 40), // what an angry ghost takes
  },
  state: {
    local: {
      charge: number({ min: 0, max: most }, 0),
      // The angry ghosts in reach. A callback reads no neighbors, so the ticks that need how many keep it.
      ghosts: number({ min: 0, max: mostRate }, 0),
    },
    neighborhood: { beam: number({ min: 0, max: 1 }, 0) },
  },
});
const p = pack.state;
const held = pack.physical.button;
pack.every(seconds(1), p.local.ghosts.set(angryGhosts)).precondition(p.local.ghosts.isNot(angryGhosts));
// Charge stops at 0.
pack.every(seconds(1), [p.local.charge.subtractClamped(pack.params.drain), p.local.charge.subtractClamped(pack.params.drain)])
  .precondition(all(held.atMost(0), p.local.charge.atLeast(1)));
pack.every(seconds(1), p.neighborhood.beam.set(1)).precondition(all(held.atLeast(1), p.local.charge.atLeast(1), p.neighborhood.beam.atMost(0)));
pack.every(seconds(1), [p.local.charge.subtractClamped(pack.params.fireDrain), p.local.charge.subtractClamped(pack.params.fireDrain)])
  .precondition(all(held.atLeast(1), p.local.charge.atLeast(1)));
pack.every(seconds(1), run(({ local, params }) => { local.charge -= steps * local.ghosts * params.haunted; }))
  .precondition(all(p.local.ghosts.atLeast(1), p.local.charge.atLeast(1)));
// A charger fills the pack.
pack.every(seconds(1), p.local.charge.set(pack.params.capacity)).precondition(all(charger.touch, p.local.charge.isNot(pack.params.capacity)));
// The beam stops when the button is released or the charge is spent.
pack.every(seconds(1), p.neighborhood.beam.set(0)).precondition(all(held.atMost(0), p.neighborhood.beam.atLeast(1)));
pack.every(seconds(1), p.neighborhood.beam.set(0)).precondition(all(p.local.charge.atMost(0), p.neighborhood.beam.atLeast(1)));
// Every beam counts.
const beaming = pack.touch.where(pack.state.neighborhood.beam.atLeast(1)).count();

export const artefact = deviceClass({
  name: "artefact",
  params: {
    capacity: runtime.number({ min: 1, max: most }, 10_000),
    goal: runtime.number({ min: 0, max: 100 }, 90), // percent of the capacity, from which its panel is green
    haunted: runtime.number({ min: 0, max: mostRate }, 100),
  },
  state: {
    local: {
      charge: number({ min: 0, max: most }, 0),
      // Its buttons change them, which nothing but a device's own state allows.
      chargeRate: number(setup.number({ min: 0, max: mostRate })),
      drainRate: number(setup.number({ min: 0, max: mostRate })),
      beams: number({ min: 0, max: mostRate }, 0),
      ghosts: number({ min: 0, max: mostRate }, 0),
    },
  },
});
const a = artefact.state;
artefact.every(seconds(1), a.local.beams.set(beaming)).precondition(a.local.beams.isNot(beaming));
artefact.every(seconds(1), a.local.ghosts.set(angryGhosts)).precondition(a.local.ghosts.isNot(angryGhosts));
// It fades first, so that beams can fill it.
artefact.every(seconds(1), [a.local.charge.subtractClamped(a.local.drainRate), a.local.charge.subtractClamped(a.local.drainRate)])
  .precondition(a.local.charge.atLeast(1));
artefact.every(seconds(1), run(({ local, params }) => {
  local.charge = Math.min(params.capacity, local.charge + steps * local.beams * local.chargeRate);
})).precondition(a.local.beams.atLeast(1));
artefact.every(seconds(1), run(({ local, params }) => { local.charge -= steps * local.ghosts * params.haunted; }))
  .precondition(all(a.local.ghosts.atLeast(1), a.local.charge.atLeast(1)));
// The organizer's buttons.
artefact.on("slower", a.local.chargeRate.subtract(1)).precondition(a.local.chargeRate.atLeast(1));
artefact.on("faster", a.local.chargeRate.addClamped(1));
artefact.on("harder", a.local.drainRate.addClamped(1));
artefact.on("softer", a.local.drainRate.subtract(1)).precondition(a.local.drainRate.atLeast(1));
artefact.on("empty", a.local.charge.set(0)).precondition(a.local.charge.atLeast(1));

export default definePackage({
  root: "partial",
  classes: [artefact, charger, ghost, pack],
  // A change is advertised at once; a device that goes silent still counts for 3 s.
  neighborhood: { advertiseEvery: seconds(1), leaveAfter: seconds(3) },
  // Semaphores first (README.md, "On semaphores"); `generic` for host tests.
  adapters: {
    artefact: { semaphore: "./artefact-semaphore.ts", generic: "./artefact-generic.ts" },
    charger: { semaphore: "./charger-semaphore.ts", generic: "./charger-generic.ts" },
    ghost: { semaphore: "./ghost-semaphore.ts", generic: "./ghost-generic.ts" },
    pack: { semaphore: "./pack-semaphore.ts", generic: "./pack-generic.ts" },
  },
});
