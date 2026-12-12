import { defineSetup } from "../authoring.js";
import * as rules from "./game.js";

// One Logic board, the root, plays alone: no device plays a class, so no device rows. The start length is a runtime
// param, which the organizer changes while the game runs, not a setup value.
export default defineSetup(rules, {
  number: 1,
  name: "Snake",
  values: {},
  devices: [],
});
