import { defineAdapter } from "../authoring.js";
import type { artefact } from "./game.js";
import { charge } from "./semaphore-screen.js";

// A semaphore (devices/semaphore) placed as an artefact. The organizer's five buttons of the rules are its two buttons'
// gestures: SW1 the charge rate, a click raising it and a double click lowering it; SW2 the fade, likewise; a click of
// both at once (`chord`) empties it. Its LEDs are its charge, as a bar of the panel's colour: green from the goal on,
// else red (README.md, "On semaphores").
defineAdapter<typeof artefact, "semaphore">(game => ({
  on: {
    sw1_clicked: () => game.events.faster(),
    sw1_double_clicked: () => game.events.slower(),
    sw2_clicked: () => game.events.harder(),
    sw2_double_clicked: () => game.events.softer(),
    chord: () => game.events.empty(),
  },
  render(_event, api) {
    const value = game.state.local.charge.get(), capacity = game.params.capacity.get();
    charge(api.leds, value, capacity, value * 100 >= game.params.goal.get() * capacity ? 0x00ff00 : 0xff0000);
  },
}));
