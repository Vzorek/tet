import { createSetup } from "../authoring.js";
import * as rules from "./game.js";

// One Logic board, the root, plays alone: no device plays a class, so nothing is linked. The start length is a runtime
// param, which the organizer changes while the game runs, not a setup value.
const setup = createSetup(rules, { number: 1, name: "Snake" });

export default setup;
