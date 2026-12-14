import {
  definePackage, deviceClass, number, plus, minus, times, div, mod, least, most, clamp,
} from "../../../ts/games/authoring.js";

// Arithmetic in rules (docs/rules.md#arithmetic), for partial_js_tests: each event computes a number and writes it, or
// tests one; the fields' own rules decide what a result past their bounds does.
export const counter = deviceClass({
  name: "counter",
  state: {
    local: {
      a: number({ min: 0, max: 100 }, 10),
      b: number({ min: 0, max: 100 }, 3),
      c: number({ min: 5, max: 50 }, 20),
    },
  },
});
const { a, b, c } = counter.state.local;
counter.on("sum", a.set(plus(a, b)));
counter.on("takes", c.add(minus(b, a)));
counter.on("below", c.set(minus(b, a)));
counter.on("quotient", a.set(div(minus(0, a), b)));
counter.on("zero", [a.set(div(a, 0)), b.set(mod(b, 0))]);
counter.on("remainder", b.set(plus(mod(minus(0, 7), 3), 5)));
counter.on("huge", a.set(times(times(4294967295, 4294967295), 4294967295)));
counter.on("smaller", [a.set(least(b, c)), b.set(most(b, c)), c.set(clamp(a, 6, minus(c.max, 1)))]);
counter.on("test", b.add(1)).precondition(a.atLeast(minus(b, 50)));
counter.on("room", c.set(minus(c.max, c)));

export default definePackage({ root: "partial", classes: [counter] });
