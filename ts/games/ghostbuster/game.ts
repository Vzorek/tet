import { all, defineGameParams, definePackage, deviceClass, global, local, neighborhood, physical, run, runtime, seconds, setup } from "../authoring.js";

/*
 * GhostBuster by its rules (tet/docs/ghostbuster-rules.md); tet/docs/ghostbuster-game.md has the mapping
 * and what tet cannot say yet.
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
  state: {
    charged: global.Bounded({ min: 0, max: mostRate }, 0),
    closed: global.Bounded({ min: 0, max: mostRate }, 0),
    unlocked: global.Max({ min: 0, max: 1 }, 0),
    won: global.Max({ min: 0, max: 1 }, 0),
  },
});
const { charged, closed, unlocked, won } = organizer.state;

// A charger; its held button is the admin signal.
export const charger = deviceClass({
  name: "charger",
  physical: { button: physical.Flag() },
  state: { admin: neighborhood.number({ min: 0, max: 1 }, 0) },
});
charger.every(seconds(1), charger.state.admin.set(1))
  .precondition(all(charger.physical.button.atLeast(1), charger.state.admin.atMost(0)));
charger.every(seconds(1), charger.state.admin.set(0))
  .precondition(all(charger.physical.button.atMost(0), charger.state.admin.atLeast(1)));

// A ghost, angry while a button is held. Nothing affects it: that a beam repels it is the players' rule.
export const ghost = deviceClass({
  name: "ghost",
  physical: { button: physical.Flag() },
  state: { angry: neighborhood.number({ min: 0, max: 1 }, 0) },
});
ghost.every(seconds(1), ghost.state.angry.set(1))
  .precondition(all(ghost.physical.button.atLeast(1), ghost.state.angry.atMost(0)));
ghost.every(seconds(1), ghost.state.angry.set(0))
  .precondition(all(ghost.physical.button.atMost(0), ghost.state.angry.atLeast(1)));
// Every angry ghost counts. The rules say `close` for an artefact, but tet has no distance between `touch` and `near`.
const angryGhosts = ghost.near.where(ghost.state.angry.atLeast(1)).count();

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
    charge: local.number({ min: 0, max: most }, 0),
    beam: neighborhood.number({ min: 0, max: 1 }, 0),
    // The angry ghosts in reach. A callback reads no neighbors, so the ticks that need how many keep it.
    ghosts: local.number({ min: 0, max: mostRate }, 0),
  },
});
const p = pack.state;
const held = pack.physical.button;
pack.every(seconds(1), p.ghosts.set(angryGhosts)).precondition(p.ghosts.isNot(angryGhosts));
// Charge stops at 0.
pack.every(seconds(1), [p.charge.subtractClamped(pack.params.drain), p.charge.subtractClamped(pack.params.drain)])
  .precondition(all(held.atMost(0), p.charge.atLeast(1)));
pack.every(seconds(1), p.beam.set(1)).precondition(all(held.atLeast(1), p.charge.atLeast(1), p.beam.atMost(0)));
pack.every(seconds(1), [p.charge.subtractClamped(pack.params.fireDrain), p.charge.subtractClamped(pack.params.fireDrain)])
  .precondition(all(held.atLeast(1), p.charge.atLeast(1)));
pack.every(seconds(1), run(({ local, params }) => { local.charge -= steps * local.ghosts * params.haunted; }))
  .precondition(all(p.ghosts.atLeast(1), p.charge.atLeast(1)));
// A charger fills the pack.
pack.every(seconds(1), p.charge.set(pack.params.capacity)).precondition(all(charger.touch, p.charge.isNot(pack.params.capacity)));
// The beam stops when the button is released or the charge is spent.
pack.every(seconds(1), p.beam.set(0)).precondition(all(held.atMost(0), p.beam.atLeast(1)));
pack.every(seconds(1), p.beam.set(0)).precondition(all(p.charge.atMost(0), p.beam.atLeast(1)));
// Every beam counts.
const beaming = pack.touch.where(pack.state.beam.atLeast(1)).count();

export const artefact = deviceClass({
  name: "artefact",
  params: {
    capacity: runtime.number({ min: 1, max: most }, 10_000),
    goal: runtime.number({ min: 0, max: 100 }, 90), // percent of the capacity
    haunted: runtime.number({ min: 0, max: mostRate }, 100),
  },
  state: {
    charge: local.number({ min: 0, max: most }, 0),
    // Its buttons change them, which nothing but a device's own state allows.
    chargeRate: local.number(setup.number({ min: 0, max: mostRate })),
    drainRate: local.number(setup.number({ min: 0, max: mostRate })),
    beams: local.number({ min: 0, max: mostRate }, 0),
    ghosts: local.number({ min: 0, max: mostRate }, 0),
    counted: local.number({ min: 0, max: 2 }, 0), // 1 among the charged, 2 having said that all are
  },
});
const a = artefact.state;
artefact.every(seconds(1), a.beams.set(beaming)).precondition(a.beams.isNot(beaming));
artefact.every(seconds(1), a.ghosts.set(angryGhosts)).precondition(a.ghosts.isNot(angryGhosts));
// It fades first, so that beams can fill it.
artefact.every(seconds(1), [a.charge.subtractClamped(a.drainRate), a.charge.subtractClamped(a.drainRate)])
  .precondition(a.charge.atLeast(1));
artefact.every(seconds(1), run(({ local, params }) => {
  local.charge = Math.min(params.capacity, local.charge + steps * local.beams * local.chargeRate);
})).precondition(a.beams.atLeast(1));
artefact.every(seconds(1), run(({ local, params }) => { local.charge -= steps * local.ghosts * params.haunted; }))
  .precondition(all(a.ghosts.atLeast(1), a.charge.atLeast(1)));
// The organizer's buttons.
artefact.on("slower", a.chargeRate.subtract(1)).precondition(a.chargeRate.atLeast(1));
artefact.on("faster", a.chargeRate.addClamped(1));
artefact.on("harder", a.drainRate.addClamped(1));
artefact.on("softer", a.drainRate.subtract(1)).precondition(a.drainRate.atLeast(1));
artefact.on("empty", a.charge.set(0)).precondition(a.charge.atLeast(1));
// Phase 1: every artefact at its goal at the same time. Each says when it is and when it no longer is; once all of them
// are, the charged ones unlock the portals. Each says so
// itself, rather than only the first: of two at once the second would be a conflict for the organizer.
artefact.every(seconds(1), [charged.add(1), a.counted.set(1)])
  .precondition(all(a.counted.atMost(0), run(({ local, params }) => local.charge * 100 >= params.goal * params.capacity)));
artefact.every(seconds(1), [charged.subtract(1), a.counted.set(0)])
  .precondition(all(a.counted.atLeast(1), run(({ local, params }) => local.charge * 100 < params.goal * params.capacity)));
artefact.every(seconds(1), [unlocked.max(1), a.counted.set(2)])
  .precondition(all(a.counted.is(1), charged.atLeast(game.params.artefacts)));

export const portal = deviceClass({
  name: "portal",
  params: {
    attack: runtime.number({ min: 0, max: mostRate }, 1),
    boostTimes: runtime.number({ min: 1, max: mostRate }, 10), // how many times as much after an admin signal
    boostFor: runtime.number({ min: 0, max: mostRate }, 5),    // seconds
  },
  state: {
    energy: local.number(setup.number({ min: 0, max: most })),
    boost: local.number({ min: 0, max: mostRate }, 0), // seconds of it left
    beams: local.number({ min: 0, max: mostRate }, 0),
    counted: local.number({ min: 0, max: 2 }, 0), // 1 among the closed, 2 having said that all are
    hue: local.number({ min: 0, max: 4 }, 0), // red, orange, yellow, green, blue
  },
});
const o = portal.state;
const open = o.energy.atLeast(1);
portal.every(seconds(1), o.beams.set(beaming)).precondition(all(open, o.beams.isNot(beaming)));
portal.every(seconds(1), run(({ local, params }) => {
  local.energy -= steps * local.beams * params.attack * (local.boost > 0 ? params.boostTimes : 1);
})).precondition(all(unlocked.atLeast(1), open, o.beams.atLeast(1)));
// Counted down before it is set, so that it lasts its seconds.
portal.every(seconds(1), o.boost.subtract(1)).precondition(o.boost.atLeast(1));
portal.every(seconds(1), o.boost.set(portal.params.boostFor))
  .precondition(all(charger.far.where(charger.state.admin.atLeast(1)), open));
// Its button cycles the colour while it is open.
portal.on("next", o.hue.add(1)).precondition(all(open, o.hue.atMost(3)));
portal.on("wrap", o.hue.set(0)).precondition(all(open, o.hue.atLeast(4)));
// Phase 2: the players win when every portal is closed.
portal.every(seconds(1), [closed.add(1), o.counted.set(1)]).precondition(all(o.counted.atMost(0), o.energy.atMost(0)));
portal.every(seconds(1), [won.max(1), o.counted.set(2)])
  .precondition(all(o.counted.is(1), closed.atLeast(game.params.portals)));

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
