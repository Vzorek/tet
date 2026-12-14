import { defineAdapter } from "../authoring.js";
import type { station } from "./game.js";

// Device type "generic": a task button for each team; shows the alarm, the supplies and whether a disaster is on.
defineAdapter<typeof station>(game => ({
  on: { redTask: () => game.events.redTask(), blueTask: () => game.events.blueTask() },
  render: () => `alarm=${game.global.alarm.get()} supplies=${game.state.supplies.get()} ${game.state.struck.get() ? "disaster" : "clear"}`,
}));
