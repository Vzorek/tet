import { defineAdapter } from "../authoring.js";
import type { game } from "./game.js";

// Device type "generic": the board in the square, and the organisers' buttons that begin and end an event in a district.
defineAdapter<typeof game>(game => ({
  on: {
    beginNorth: () => game.events.beginNorth(), beginSouth: () => game.events.beginSouth(),
    endNorth: () => game.events.endNorth(), endSouth: () => game.events.endSouth(),
  },
  // The setup's names are not in the adapter: a team shows by its place in the list, and only once it scored.
  render(_event, api) {
    let teams = "";
    for (let team = 0; team < 16; ++team) {
      const points = game.global[`teams.${team}.points`].get();
      if (points) teams += ` ${team}:${points}`;
    }
    api.text(`teams${teams} alarm=${game.global.alarm.get()}`);
  },
}));
