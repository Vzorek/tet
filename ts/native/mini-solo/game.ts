import { definePackage, DeviceClass, object, local } from "../authoring.js";
export const player = new DeviceClass("player", {
  state: object({
    coins: local.number({ min: 0, max: 100000 }, 0),
    discoveries: local.GCounter(),
  }),
});

// Guarded scalar events whose merge equals the action: nothing needs root reconciliation, so the package stays mini.
const earn = player.state.coins.add(1);
player.registerEvent("earn", player.state.coins.atLeast(0), earn, earn);
const spend = player.state.coins.subtractClamped(1);
player.registerEvent("spend", player.state.coins.atLeast(1), spend, spend);
player.registerEvent("discover", player.state.discoveries.add(1));

// Boards play the player on generic host hardware, which needs an adapter entry.
export default definePackage({ classes: [player], adapters: { player: { generic: "./player-generic.ts" } } });
