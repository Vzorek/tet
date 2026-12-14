import { defineAdapter } from "../authoring.js";
import type { game } from "./game.js";

// Device type "generic": the board in the square, and the organisers' buttons that begin and end an event in a district.
defineAdapter<typeof game>(game => ({
  on: {
    beginNorth: () => game.events.beginNorth(), beginSouth: () => game.events.beginSouth(),
    endNorth: () => game.events.endNorth(), endSouth: () => game.events.endSouth(),
  },
  render: () => `teams=${[0, 1, 2, 3].map(team => game.global[`teams.${team}.points`].get()).join(",")} alarm=${game.global.alarm.get()}`,
}));
