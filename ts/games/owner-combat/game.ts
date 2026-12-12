import { definePackage, deviceClass, event, setup, number, Bounded, defineGame } from "../authoring.js";

// The medkits of the field: a value of the game, which every player draws from.
export const game = defineGame({ state: { global: { medkits: Bounded({ min: 0, max: 10 }, 10) } } });

const player = deviceClass({
  name: "player",
  params: {
    strength: setup.number({ min: 100, max: 100 }),
  },
  state: { local: {
    health: number({ min: 0, max: 100 }, 100),
    shots: number({ min: 0, max: 100 }, 0),
  } },
});

player.on("storm", player.state.local.health.subtractClamped(100)).precondition(player.state.local.health.atLeast(1));

// Target zero records a practice shot without an external effect.
const fire = player.input("fire", { target: event.u32(0, 0xffffffff) });
player.on(fire, player.state.local.shots.add(1)).precondition(player.state.local.health.atLeast(1));

const incoming = player.input("hit", {
  attacker: event.u32(1, 0xffffffff),
  damage: event.u32(100, 100),
  sequence: event.u32(1, 0xffffffff),
});
player.on(incoming, player.state.local.health.subtractClamped(incoming.damage)).precondition(player.state.local.health.atLeast(1));

// A player heals with a medkit. Two out of each other's reach may take the last one: the root keeps the first, and the
// later heal's merge takes its health back, which only corrections "liveCorrections" allows (docs/full-root.md).
player.on("heal", [player.state.local.health.addClamped(50), game.state.global.medkits.subtract(1)])
  .precondition(game.state.global.medkits.atLeast(1), player.state.local.health.subtractClamped(50), "auto");

export default definePackage({ root: "full", corrections: "liveCorrections", classes: [player] });
