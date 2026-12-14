import { createSetup } from "../authoring.js";
import * as rules from "./game.js";

// Two teams; the boxes named A and B play for the foxes, C for the owls.
const setup = createSetup(rules, { number: 1, name: "Foxes and owls" });
setup.setParams({ teamNames: ["Foxes", "Owls"] });

const player = setup.materialize(rules.player);
player.linkByName("A", { team: "Foxes" });
player.linkByName("B", { team: "Foxes" });
player.linkByName("C", { team: "Owls" });

export default setup;
