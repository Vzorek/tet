import { defineAdapter } from "../authoring.js";
import type { station, game } from "./game.js";

// Device type "generic": the task button of the station's team; shows the alarm, the supplies and whether a disaster
// is on.
defineAdapter<[typeof station, typeof game]>(game => ({
  on: { task: () => game.events.task() },
  render: (_event, api) => api.text(`alarm=${game.state.global.alarm.get()} supplies=${game.state.local.supplies.get()} ${game.state.local.struck.get() ? "disaster" : "clear"}`),
}));
