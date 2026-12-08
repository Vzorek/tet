import { definePackage, DeviceClass, object, local } from "../authoring.js";
export const player = new DeviceClass("player", {
  state: object({ discoveries: local.GCounter() }),
});
player.registerEvent("discover", player.state.discoveries.add(1));
// Devices play the player class on the "generic" device type, which needs a device adapter entry.
export default definePackage({ classes: [player], adapters: { player: { generic: "./player-generic.ts" } } });
