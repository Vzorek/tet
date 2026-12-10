import { definePackage, deviceClass, event, local, neighborhood, setup } from "../authoring.js";

const root = deviceClass({ name: "root", singleton: true, state: {} });
const player = deviceClass({
  name: "player",
  params: {
    strength: setup.number({ min: 100, max: 100 }),
  },
  state: {
    health: local.number({ min: 0, max: 100 }, 100),
    shots: local.number({ min: 0, max: 100 }, 0),
  },
});

const storm = player.state.health.subtractClamped(100);
player.on("storm", storm).precondition(player.state.health.atLeast(1), storm);

// Target zero records a practice shot without an external effect.
const fire = player.input("fire", { target: event.u32(0, 0xffffffff) });
const shot = player.state.shots.add(1);
player.on(fire, shot).precondition(player.state.health.atLeast(1), shot);

const incoming = player.input("hit", {
  attacker: event.u32(1, 0xffffffff),
  damage: event.u32(100, 100),
  sequence: event.u32(1, 0xffffffff),
});
const hit = player.state.health.subtractClamped(incoming.damage);
player.on(incoming, hit).precondition(player.state.health.atLeast(1), hit);

// The game that keeps today's whole-event replay covered: the root sends `storm` down into a player's history, which
// only remoteReconciliation: "always" allows, and its merge actions write local fields.
export default definePackage({ root: "full", remoteReconciliation: "always", classes: [root, player] });
