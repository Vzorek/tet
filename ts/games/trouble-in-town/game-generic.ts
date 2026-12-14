import { defineAdapter } from "../authoring.js";
import type { game } from "./game.js";

// Device type "generic": the board in the square, and the organisers' disaster buttons.
defineAdapter<typeof game>(game => ({
  on: { disasterNorth: () => game.events.disasterNorth(), disasterSouth: () => game.events.disasterSouth() },
  render: () => `red=${game.global.red.get()} blue=${game.global.blue.get()} alarm=${game.global.alarm.get()}`,
}));
