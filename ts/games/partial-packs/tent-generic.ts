import { defineAdapter } from "../authoring.js";
import type { tent } from "./game.js";

defineAdapter<typeof tent>(game => ({
  on: { pay: () => game.events.pay() },
  render() { return `paid=${game.state.paid.get()}`; },
}));
