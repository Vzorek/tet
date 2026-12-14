import { defineAdapter, definePoll } from "../authoring.js";
import type { pack, game } from "./game.js";

// Device type "generic": a button per event, and the hardware's "button" and "battery" readings as the pack's trigger
// and battery. The poll function shares no mutable variable with the adapter (docs/rules.md).
defineAdapter<[typeof pack, typeof game]>(game => ({
  on: {
    check: () => game.events.check(),
    alarm: () => game.events.alarm(),
    buy: () => game.events.buy(),
    survey: () => game.events.survey(),
  },
  render(_event, api) {
    api.text(`charge=${game.state.local.charge.get()} beam=${game.state.neighborhood.beam.get()} shots=${game.state.global.shots.get()} ` +
      `cell=${game.state.local.cell.get()} shielded=${game.state.local.shielded.get()} points=${game.state.local.points.get()} ` +
      `trapped=${game.state.local.trapped.get()} busted=${game.state.local.busted.get()}`);
  },
}));

definePoll<typeof pack>((_now, hardware) => ({
  trigger: hardware.read("button") > 0,
  battery: hardware.read("battery"),
}));
