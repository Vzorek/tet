import { createSetup } from "../authoring.js";
import * as rules from "./game.js";

// A short chain: router A makes blue cargo, B turns blue into red, and C, the goal, takes red, over the links A-B and
// B-C. Blue and red cards are trucks. The round lasts 900 s.
const setup = createSetup(rules, { number: 1, name: "Short chain" });
setup.setParams({ duty: 1, round: 900, routers: ["A", "B", "C"], network: ["A-B", "B-C"] });

setup.materialize(rules.source).linkByName("A", { duration: 20_000, capacity: 20, outAmount: 2, out: "blue" });
setup.materialize(rules.factory).linkByName("B", { duration: 30_000, capacity: 20, in1Amount: 2, in2Amount: 0, outAmount: 1,
  in1: "blue", in2: "none", out: "red" });
setup.materialize(rules.sink).linkByName("C", { duration: 10_000, in1Amount: 3, in2Amount: 0, in3Amount: 0,
  in1: "red", in2: "none", in3: "none" });

const truck = setup.materialize(rules.truck);
truck.linkByColour(2);
truck.linkByColour(5);

export default setup;
