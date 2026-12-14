import { defineAdapter } from "../authoring.js";
import type { game } from "./game.js";

// Device type "generic": the board in the square, and the organisers' buttons that begin and end an event in a district.
defineAdapter<typeof game>(game => ({
  on: {
    beginNorth: () => game.events.beginNorth(), beginSouth: () => game.events.beginSouth(),
    endNorth: () => game.events.endNorth(), endSouth: () => game.events.endSouth(),
  },
  // Each team that scored, by the name the setup gives it.
  render(_event, api) {
    const { teams, alarm } = game.state.global;
    let board = "";
    for (const team of teams.entries()) {
      const points = team.value.points.get();
      if (points) board += ` ${team.name}:${points}`;
    }
    api.text(`teams${board} alarm=${alarm.get()}`);
  },
}));
