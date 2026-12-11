import { defineSetup } from "../authoring.js";
import * as rules from "./game.js";

// Two teams; the boxes named A and B play for the foxes, C for the owls.
export default defineSetup(rules, {
  number: 1,
  name: "Foxes and owls",
  values: { teamNames: ["Foxes", "Owls"] },
  devices: [
    { name: "A", class: "player", values: { team: "Foxes" } },
    { name: "B", class: "player", values: { team: "Foxes" } },
    { name: "C", class: "player", values: { team: "Owls" } },
  ],
});
