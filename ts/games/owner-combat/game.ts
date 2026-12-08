import { definePackage, DeviceClass, event, local, neighborhood, object, setup } from "../authoring.js";

const root = new DeviceClass("root", { state: object({}) }, { singleton: true });
const player = new DeviceClass("player", {
  info: object({
    strength: neighborhood.number({ min: 100, max: 100 }, setup.fromBundle("strength")),
  }),
  state: object({
    health: local.number({ min: 0, max: 100 }, 100),
    shots: local.number({ min: 0, max: 100 }, 0),
  }),
});

const storm = player.state.health.subtractClamped(100);
player.registerEvent("storm", player.state.health.atLeast(1), storm, storm);

// Target zero records a practice shot without an external effect.
const fire = event.capture({ target: event.u32(0, 0xffffffff) });
const shot = player.state.shots.add(1);
player.registerEvent("fire", fire, player.state.health.atLeast(1), shot, shot);

const incoming = event.capture({
  attacker: event.u32(1, 0xffffffff),
  damage: event.u32(100, 100),
  sequence: event.u32(1, 0xffffffff),
});
const hit = player.state.health.subtractClamped(incoming.damage);
player.registerEvent("hit", incoming, player.state.health.atLeast(1), hit, hit);

// The game that keeps today's whole-event replay covered: the root sends `storm` down into a player's history, which
// only remoteReconciliation: "always" allows, and its merge actions write local fields.
export default definePackage({ root: "full", remoteReconciliation: "always", classes: [root, player] });
