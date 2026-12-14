import { defineAdapter } from "../authoring.js";
import type { station } from "./game.js";

// Device type "generic": the task button of the station's team; shows the alarm, the supplies and whether a disaster
// is on.
defineAdapter<typeof station>(game => ({
  on: { task: () => game.events.task() },
  render(_event, api) {
    api.text(`alarm=${game.global.alarm.get()} supplies=${game.state.supplies.get()} ${game.state.struck.get() ? "disaster" : "clear"}`);
  },
}));
