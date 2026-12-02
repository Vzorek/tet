import { definePackage, DeviceClass, object, local } from "../authoring.js";
export const player = new DeviceClass("player", {
  state: object({ discoveries: local.GCounter() }),
});
player.registerEvent("discover", player.state.discoveries.add(1));
// Boards play the player on generic host hardware, which needs an adapter entry.
export default definePackage({ classes: [player], adapters: { player: { generic: "./player-generic.ts" } } });
