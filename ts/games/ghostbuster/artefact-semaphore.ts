import { defineAdapter } from "../authoring.js";
import type { artefact } from "./game.js";

// A semaphore (devices/semaphore) placed as an artefact. The organizer's five buttons of the rules are its two buttons'
// gestures: SW1 the charge rate, a click raising it and a double click lowering it; SW2 the fade, likewise; a click of
// both at once (`chord`) empties it. It prints the panel's colour, green from the goal on, else red, then the numbers
// (README.md, "On semaphores").
defineAdapter<typeof artefact, "semaphore">(game => ({
  on: {
    sw1_clicked: () => game.events.faster(),
    sw1_double_clicked: () => game.events.slower(),
    sw2_clicked: () => game.events.harder(),
    sw2_double_clicked: () => game.events.softer(),
    chord: () => game.events.empty(),
  },
  render() {
    const charge = game.state.charge.get();
    return `${charge * 100 >= game.params.goal.get() * game.params.capacity.get() ? "green" : "red"} charge=${charge} chargeRate=${game.state.chargeRate.get()} ` +
      `beams=${game.state.beams.get()} drainRate=${game.state.drainRate.get()}`;
  },
}));
