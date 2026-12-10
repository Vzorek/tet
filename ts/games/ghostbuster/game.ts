import {
  all, definePackage, deviceClass, invariant, local, lowest, neighborhood, physical, seconds,
  setup,
} from "../authoring.js";

/*
 * GhostBuster (repository `GhostBuster`: `fw`, `fw-charger`, `fw-navigator`, `fw-artefact`, `fw-portal`),
 * rules only. Every device there broadcasts a key every 500 ms and each receiver applies it by its own RSSI threshold.
 * A player's pack drains its charge, and while its button is held it beams (`player`) at a faster drain. The beam
 * charges an artefact near it and drains a portal near it; it does nothing to ghosts, which receive nothing: the
 * players' rule that a beam repels a ghost is kept by people, not devices. A ghost's button makes it angry, which
 * drains packs and artefacts in reach. A charger refills packs near it, and its button (a pack in charger mode) boosts
 * the beam's damage to a portal tenfold for five seconds. A portal drained to zero closes for good. The players win
 * when every artefact is above 90 % of its charge at once, which the root reports through the
 * `goal still open` game invariant. See tet/docs/ghostbuster-game.md for the mapping and the gaps.
 *
 * Here every broadcast is an advertised field, every receive rule a tick bound to the nearest neighbor that matches,
 * and each RSSI threshold a range: −50 dBm is `touch` and −70 dBm `near`, tet's default thresholds. A tick is at least
 * a second, so each 500 ms rule applies twice its amount once a second.
 *
 * GAPS not marked at a rule: the pack's boot menu that picks player, charger or ghost (a tet device plays the class it
 * declares); a reboot, which in the original resets every value (the portal reopens at a third), while tet replays the
 * journal; and the charger node's web form.
 */

// The capacities. They are field bounds, which the build
// fixes, so they are the definition's and not a run's. The build takes names and literals only, no arithmetic, so
// related values are spelled out.
const packCapacity = 360;
const packNotFull = 359; // packCapacity - 1
const artefactCapacity = 10_000;
const artefactNotFull = 9_999; // artefactCapacity - 1
const portalCapacity = 10_000;
// The thresholds and rates are each device's setup values, which the organizer sets per run in the setup's rows;
// tet/docs/ghostbuster-game.md lists the
// defaults, the original's. A rate is per packet, and a rule applies it twice a second, at two packets a second.
const rateMax = 1_000;

// The root's class. GAP (root): the original has no root and no organizer device, but a game with a full root in the
// default mode needs its root to play a class (`PartialRun` opens no run for a non-member); this one has no state
// and no rules.
export const organizer = deviceClass({ name: "organizer", singleton: true, state: {} });

// A charger: the stationary charger node (`fw-charger`) or a pack in charger mode (`fw`), whose held button sends
// `admin` instead of `charger`.
export const charger = deviceClass({
  name: "charger",
  physical: { button: physical.Flag() },
  state: { admin: neighborhood.number({ min: 0, max: 1 }, 0) },
});
charger.every(seconds(1), charger.state.admin.set(1))
  .precondition(all(charger.physical.button.atLeast(1), charger.state.admin.atMost(0)));
charger.every(seconds(1), charger.state.admin.set(0))
  .precondition(all(charger.physical.button.atMost(0), charger.state.admin.atLeast(1)));

// A ghost (`fw-navigator`, or a pack in ghost mode): `angry` while any button is held, else `ghost`, which nobody reads.
export const ghost = deviceClass({
  name: "ghost",
  physical: { button: physical.Flag() },
  state: { angry: neighborhood.number({ min: 0, max: 1 }, 0) },
});
ghost.every(seconds(1), ghost.state.angry.set(1))
  .precondition(all(ghost.physical.button.atLeast(1), ghost.state.angry.atMost(0)));
ghost.every(seconds(1), ghost.state.angry.set(0))
  .precondition(all(ghost.physical.button.atMost(0), ghost.state.angry.atLeast(1)));

// A player's pack (`fw` in player mode): charge up to its capacity, from 0. `beam` is its `player` broadcast.
export const pack = deviceClass({
  name: "pack",
  physical: { button: physical.Flag() },
  // `p_dis`, `p_active_dis` and an angry ghost's take.
  params: {
    drain: setup.number({ min: 0, max: rateMax }),
    fireDrain: setup.number({ min: 0, max: rateMax }),
    haunted: setup.number({ min: 0, max: rateMax }),
  },
  state: {
    charge: local.number({ min: 0, max: packCapacity }, 0),
    beam: neighborhood.number({ min: 0, max: 1 }, 0),
  },
});
const p = pack.state;
const pi = pack.params;
const held = pack.physical.button;
// A class's ticks that fall due together run in this order, so a pack that ends a second empty has been haunted
// and refilled before its beam stops.
// Standby drain `p_dis`, beam drain `p_active_dis` a loop. GAP (tuning): the charger node's broadcast rates.
// The original lets an idle pack's charge go below zero, which was not intended; here it stops at 0.
pack.every(seconds(1), [p.charge.subtractClamped(pi.drain), p.charge.subtractClamped(pi.drain)])
  .precondition(all(held.atMost(0), p.charge.atLeast(1)));
pack.every(seconds(1), [p.beam.set(1), p.charge.subtractClamped(pi.fireDrain), p.charge.subtractClamped(pi.fireDrain)])
  .precondition(all(held.atLeast(1), p.charge.atLeast(1)));
// `angry` at −70 dBm or stronger takes `haunted` a message. GAP (one neighbor): the nearest angry ghost counts, not
// each one.
const haunt = ghost.near.where(ghost.state.angry.atLeast(1));
pack.every(seconds(1), [p.charge.subtractClamped(pi.haunted), p.charge.subtractClamped(pi.haunted)])
  .precondition(all(haunt, p.charge.atLeast(1)));
// `charger` at −50 dBm or stronger adds the packet's value, a rolling counter, so in practice it refills the pack; the
// port fills it to capacity.
const dock = charger.touch;
pack.every(seconds(1), p.charge.addClamped(packCapacity)).precondition(all(dock, p.charge.atMost(packNotFull)));
// The beam stops when the button is released or the charge is spent: a guard has no "or", so one tick for each.
pack.every(seconds(1), p.beam.set(0)).precondition(all(held.atMost(0), p.beam.atLeast(1)));
pack.every(seconds(1), p.beam.set(0)).precondition(all(p.charge.atMost(0), p.beam.atLeast(1)));

// The artefact (`fw-artefact`): charge up to 10,000, shown green above `green`. Its rates start at the charger node's
// `a_char` and `a_dis` and are tuned by its own buttons. GAP (tuning): the charger node's broadcast rates. `goal` is
// the players' (below), `haunted` an angry ghost's take.
export const artefact = deviceClass({
  name: "artefact",
  params: {
    goal: setup.number({ min: 0, max: artefactCapacity }),
    green: setup.number({ min: 0, max: artefactCapacity }),
    haunted: setup.number({ min: 0, max: rateMax }),
  },
  state: {
    charge: local.number({ min: 0, max: artefactCapacity }, 0),
    chargeRate: local.number(setup.number({ min: 0, max: 100 })),
    drainRate: local.number(setup.number({ min: 0, max: 100 })),
  },
});
const a = artefact.state;
// A beaming pack at −50 dBm or stronger charges it. GAP (one neighbor): the nearest beaming pack counts.
const beamer = pack.touch.where(pack.state.beam.atLeast(1));
artefact.every(seconds(1), [a.charge.addClamped(a.chargeRate), a.charge.addClamped(a.chargeRate)])
  .precondition(all(beamer, a.charge.atMost(artefactNotFull)));
artefact.every(seconds(1), [a.charge.subtractClamped(a.drainRate), a.charge.subtractClamped(a.drainRate)])
  .precondition(a.charge.atLeast(1));
// `angry` takes `haunted` a message. GAP (distance): the original's −60 dBm is between tet's two thresholds; this is −70.
const spook = ghost.near.where(ghost.state.angry.atLeast(1));
artefact.every(seconds(1), [a.charge.subtractClamped(artefact.params.haunted), a.charge.subtractClamped(artefact.params.haunted)])
  .precondition(all(spook, a.charge.atLeast(1)));
// Its buttons: Left and Right the charge rate, Up and Down the drain rate, Enter empties it. The original's rates have
// no bounds, so a negative charge rate would let a beam drain it; here they stop at 0.
artefact.on("slower", a.chargeRate.subtract(1)).precondition(a.chargeRate.atLeast(1));
artefact.on("faster", a.chargeRate.add(1)).precondition(a.chargeRate.atMost(99));
artefact.on("harder", a.drainRate.add(1)).precondition(a.drainRate.atMost(99));
artefact.on("softer", a.drainRate.subtract(1)).precondition(a.drainRate.atLeast(1));
artefact.on("empty", a.charge.set(0)).precondition(a.charge.atLeast(1));

// The portal (`fw-portal`): energy up to 10,000, from `energy`. A beaming pack at −50 dBm or stronger takes
// `attack` a packet (the original's `a_char`, kept apart from the artefact's), `blast` within 5 s of
// an `admin` packet; at 0 it closes and ignores everything. GAP (one neighbor): the nearest beaming pack counts.
export const portal = deviceClass({
  name: "portal",
  params: {
    attack: setup.number({ min: 0, max: rateMax }),
    blast: setup.number({ min: 0, max: rateMax }),
  },
  state: {
    energy: local.number(setup.number({ min: 0, max: portalCapacity })),
    boost: local.number({ min: 0, max: 5 }, 0), // seconds of the admin boost left
    hue: local.number({ min: 0, max: 4 }, 0),   // red, orange, yellow, green, blue
  },
});
const o = portal.state;
const open = o.energy.atLeast(1);
const admin = charger.far.where(charger.state.admin.atLeast(1));
const attacker = pack.touch.where(pack.state.beam.atLeast(1));
portal.every(seconds(1), [o.energy.subtractClamped(portal.params.attack), o.energy.subtractClamped(portal.params.attack)])
  .precondition(all(attacker, open, o.boost.atMost(0)));
portal.every(seconds(1), [o.energy.subtractClamped(portal.params.blast), o.energy.subtractClamped(portal.params.blast)])
  .precondition(all(attacker, open, o.boost.atLeast(1)));
portal.every(seconds(1), o.boost.set(5)).precondition(all(admin, open));
portal.every(seconds(1), o.boost.subtract(1)).precondition(o.boost.atLeast(1));
// Its button cycles the colour while it is open; a guard has no modulo, so the last colour wraps by its own event.
portal.on("next", o.hue.add(1)).precondition(all(open, o.hue.atMost(3)));
portal.on("wrap", o.hue.set(0)).precondition(all(open, o.hue.atLeast(4)));

export default definePackage({
  root: "full",
  classes: [artefact, charger, ghost, organizer, pack, portal],
  // The players' goal, as a game invariant the root checks: it holds while some artefact is at or below its goal, and once
  // every artefact is above it the organizer is warned `invariant "goal still open" does not hold`, the goal reached.
  // GAP (win): nothing ends the run or tells the players. GAP (at once): the root's views lag each device by up to one
  // open merged run of `fade` (at most 10 s) plus the upload, so "at the same time" is judged over views that may be
  // seconds apart.
  // The goal is each artefact's setup value; the setup gives every artefact the same one, and the invariant compares the
  // lowest charge with the lowest goal.
  invariants: [invariant("goal still open", lowest(artefact.state.charge).atMost(lowest(artefact.params.goal)))],
  // The original applies each packet as it arrives; here a neighbor's change is advertised at once and a neighbor
  // that goes quiet still counts until it leaves. GAP (leaving): up to 3 s of effect after a device goes silent.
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
