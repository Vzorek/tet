import { definePackage, DeviceClass, object, local } from "../authoring.js";
const player = new DeviceClass("player", {
  state: object({ discoveries: local.GCounter() }),
});
player.registerEvent("discover", player.state.discoveries.add(1));
export default definePackage({ classes: [player] });
