import { definePackage, deviceClass, Sum } from "../authoring.js";
export const player = deviceClass({
  name: "player",
  state: { local: { discoveries: Sum() } },
});
player.on("discover", player.state.local.discoveries.add(1));
// Devices play the player class on the "generic" device type, which needs a device adapter entry.
export default definePackage({ root: "partial", classes: [player], adapters: { player: { generic: "./player-generic.ts" } } });
