import {
  all, defineGameParams, definePackage, deviceClass, physical, run, runtime, seconds, setup, Bounded, Max,
  number,
} from "../authoring.js";

/*
 * GhostBuster by its rules, as far as tet can
 * say them.
 *
 * Every device there acts twice a second on the signals it hears. Here a signal is an advertised field, and a rule a
 * tick, which is at least a second: so each rule applies two steps at once. A class's ticks that fall due together run
 * in this order, each on the state the one before left.
 */
const steps = 2;

// The most a field may hold, which the build fixes; what a game uses of it are params.
const most = 60_000;
const mostRate = 1_000;

// How many there are, which the setup says: a device that no one has heard of must not be missed.
export const game = defineGameParams({
  artefacts: setup.number({ min: 1, max: mostRate }),
  portals: setup.number({ min: 1, max: mostRate }),
});

// The root's. Its shared values are what every device must know of the others: how many artefacts are charged, how
// many portals are closed, and the two things that happen once, for good.
export const organizer = deviceClass({
  name: "organizer",
  singleton: true,
  state: { global: {
    charged: Bounded({ min: 0, max: mostRate }, 0),
    closed: Bounded({ min: 0, max: mostRate }, 0),
    unlocked: Max({ min: 0, max: 1 }, 0),
    won: Max({ min: 0, max: 1 }, 0),
  } },
});
const { charged, closed, unlocked, won } = organizer.state.global;

// A charger; its held button is the admin signal.
export const charger = deviceClass({
  name: "charger",
  physical: { button: physical.Flag() },
  state: { neighborhood: { admin: number({ min: 0, max: 1 }, 0) } },
});
charger.every(seconds(1), charger.state.neighborhood.admin.set(1))
  .precondition(all(charger.physical.button.atLeast(1), charger.state.neighborhood.admin.atMost(0)));
charger.every(seconds(1), charger.state.neighborhood.admin.set(0))
  .precondition(all(charger.physical.button.atMost(0), charger.state.neighborhood.admin.atLeast(1)));

// A ghost, angry while a button is held. Nothing affects it: that a beam repels it is the players' rule.
export const ghost = deviceClass({
  name: "ghost",
  physical: { button: physical.Flag() },
  state: { neighborhood: { angry: number({ min: 0, max: 1 }, 0) } },
});
ghost.every(seconds(1), ghost.state.neighborhood.angry.set(1))
  .precondition(all(ghost.physical.button.atLeast(1), ghost.state.neighborhood.angry.atMost(0)));
ghost.every(seconds(1), ghost.state.neighborhood.angry.set(0))
  .precondition(all(ghost.physical.button.atMost(0), ghost.state.neighborhood.angry.atLeast(1)));
// Every angry ghost counts. The rules say `close` for an artefact, but tet has no distance between `touch` and `near`.
const angryGhosts = ghost.near.where(ghost.state.neighborhood.angry.atLeast(1)).count();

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
    goal: runtime.number({ min: 0, max: 100 }, 90), // percent of the capacity
    haunted: runtime.number({ min: 0, max: mostRate }, 100),
  },
  state: { local: {
    charge: number({ min: 0, max: most }, 0),
    // Its buttons change them, which nothing but a device's own state allows.
    chargeRate: number(setup.number({ min: 0, max: mostRate })),
    drainRate: number(setup.number({ min: 0, max: mostRate })),
    beams: number({ min: 0, max: mostRate }, 0),
    ghosts: number({ min: 0, max: mostRate }, 0),
    counted: number({ min: 0, max: 2 }, 0), // 1 among the charged, 2 having said that all are
  } },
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
// Phase 1: every artefact at its goal at the same time. Each says when it is and when it no longer is; once all of them
// are, the charged ones unlock the portals. Each says so
// itself, rather than only the first: of two at once the second would be a conflict for the organizer.
artefact.every(seconds(1), [charged.add(1), a.local.counted.set(1)])
  .precondition(all(a.local.counted.atMost(0), run(({ local, params }) => local.charge * 100 >= params.goal * params.capacity)));
artefact.every(seconds(1), [charged.subtract(1), a.local.counted.set(0)])
  .precondition(all(a.local.counted.atLeast(1), run(({ local, params }) => local.charge * 100 < params.goal * params.capacity)));
artefact.every(seconds(1), [unlocked.max(1), a.local.counted.set(2)])
  .precondition(all(a.local.counted.is(1), charged.atLeast(game.params.artefacts)));

export const portal = deviceClass({
  name: "portal",
  params: {
    attack: runtime.number({ min: 0, max: mostRate }, 1),
    boostTimes: runtime.number({ min: 1, max: mostRate }, 10), // how many times as much after an admin signal
    boostFor: runtime.number({ min: 0, max: mostRate }, 5),    // seconds
  },
  state: { local: {
    energy: number(setup.number({ min: 0, max: most })),
    boost: number({ min: 0, max: mostRate }, 0), // seconds of it left
    beams: number({ min: 0, max: mostRate }, 0),
    counted: number({ min: 0, max: 2 }, 0), // 1 among the closed, 2 having said that all are
    hue: number({ min: 0, max: 4 }, 0), // red, orange, yellow, green, blue
  } },
});
const o = portal.state;
const open = o.local.energy.atLeast(1);
portal.every(seconds(1), o.local.beams.set(beaming)).precondition(all(open, o.local.beams.isNot(beaming)));
portal.every(seconds(1), run(({ local, params }) => {
  local.energy -= steps * local.beams * params.attack * (local.boost > 0 ? params.boostTimes : 1);
})).precondition(all(unlocked.atLeast(1), open, o.local.beams.atLeast(1)));
// Counted down before it is set, so that it lasts its seconds.
portal.every(seconds(1), o.local.boost.subtract(1)).precondition(o.local.boost.atLeast(1));
portal.every(seconds(1), o.local.boost.set(portal.params.boostFor))
  .precondition(all(charger.far.where(charger.state.neighborhood.admin.atLeast(1)), open));
// Its button cycles the colour while it is open.
portal.on("next", o.local.hue.add(1)).precondition(all(open, o.local.hue.atMost(3)));
portal.on("wrap", o.local.hue.set(0)).precondition(all(open, o.local.hue.atLeast(4)));
// Phase 2: the players win when every portal is closed.
portal.every(seconds(1), [closed.add(1), o.local.counted.set(1)]).precondition(all(o.local.counted.atMost(0), o.local.energy.atMost(0)));
portal.every(seconds(1), [won.max(1), o.local.counted.set(2)])
  .precondition(all(o.local.counted.is(1), closed.atLeast(game.params.portals)));

export default definePackage({
  root: "full",
  classes: [artefact, charger, ghost, organizer, pack, portal],
  // A change is advertised at once; a device that goes silent still counts for 3 s.
  neighborhood: { advertiseEvery: seconds(1), leaveAfter: seconds(3) },
  adapters: {
    artefact: { generic: "./artefact-generic.ts" },
    charger: { generic: "./charger-generic.ts" },
    ghost: { generic: "./ghost-generic.ts" },
    organizer: { generic: "./organizer-generic.ts" },
    pack: { generic: "./pack-generic.ts" },
    portal: { generic: "./portal-generic.ts" },
  },
});
