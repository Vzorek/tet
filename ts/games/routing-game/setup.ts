import { defineSetup } from "../authoring.js";
import * as rules from "./game.js";

// A short chain: router A makes blue cargo, B turns blue into red, and C, the goal, takes red. A link is a bit for
// each linked router, bit 0 for A. Blue and red cards are trucks. The round lasts 900 s.
export default defineSetup(rules, {
  number: 1,
  name: "Short chain",
  values: { duty: 1, round: 900 },
  devices: [
    { name: "A", class: "source", values: { duration: 20_000, capacity: 20, outAmount: 2, out: "blue", links: 0b010 } },
    { name: "B", class: "factory", values: { duration: 30_000, capacity: 20, in1Amount: 2, in2Amount: 0, outAmount: 1,
      in1: "blue", in2: "none", out: "red", links: 0b101 } },
    { name: "C", class: "sink", values: { duration: 10_000, in1Amount: 3, in2Amount: 0, in3Amount: 0,
      in1: "red", in2: "none", in3: "none", links: 0b010 } },
  ],
  cards: [
    { colour: 2, class: "truck" },
    { colour: 5, class: "truck" },
  ],
});
