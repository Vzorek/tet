import { definePackage, DeviceClass, random, sequence, object, local, global } from "../authoring.js";

const player = new DeviceClass("player", {
  info: object({ maxHealth: local.number(100) }),
  state: object({
    health: local.number({ min: 0, max: 100 }, 100),
    gold: local.number(0),
    discoveries: global.GCounter(),
  }),
});

const rolls = random.capture({
  damage: random.u32(5, 20),
  loot: random.list(3, random.u32(1, 10)),
});

const explore = sequence(
  player.state.health.subtractClamped(rolls.damage),
  player.state.gold.add(rolls.loot.at(0)),
  player.state.gold.add(rolls.loot.at(1)),
  player.state.gold.add(rolls.loot.at(2)),
);

// An accepted exploration keeps its original damage and loot if reconciliation
// later establishes that the explorer should already have been dead.
player.registerEvent("explore", rolls, player.state.health.atLeast(1), explore, explore);

// The test triggers this environment input by time; it changes only this
// player device's state. Event dissemination belongs to the surrounding runtime.
const storm = player.state.health.subtractClamped(player.info.maxHealth);
player.registerEvent("storm", player.state.health.atLeast(0), storm, storm);

// Each player device's discovery count grows monotonically and is visible globally.
player.registerEvent("discover", player.state.discoveries.add(1));

export default definePackage({ root: "full", remoteReconciliation: "always", classes: [player] });
