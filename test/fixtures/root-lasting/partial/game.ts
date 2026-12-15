import { definePackage } from "../../../../ts/games/authoring.js";
import { game, player, storm } from "../storm.js";

export { game, player, storm };

export default definePackage({
  root: "partial",
  classes: [player],
  adapters: { game: { generic: "../game-generic.ts" }, player: { generic: "../player-generic.ts" } },
});
