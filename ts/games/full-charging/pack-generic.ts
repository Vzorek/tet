import { defineAdapter, definePoll } from "../authoring.js";
import type { pack } from "./game.js";

// Device type "generic": a button per event, and the hardware's "button" and "battery" readings as the pack's trigger
// and battery. Arriving, departing and the ticks are the runtime's, not a button's.
defineAdapter<typeof pack>(game => ({
  on: {
    draw: () => game.events.draw(),
    survey: () => game.events.survey(),
    check: () => game.events.check(),
    watch: () => game.events.watch(),
  },
  render(_event, api) {
    api.text(`charge=${game.state.local.charge.get()} beam=${game.state.neighborhood.beam.get()} shots=${game.state.local.shots.get()} ` +
      `docked=${game.state.local.docked.get()} undocked=${game.state.local.undocked.get()} station=${game.state.local.station.get()} ` +
      `best=${game.state.local.best.get()} cell=${game.state.local.cell.get()} shielded=${game.state.local.shielded.get()} ` +
      `ward=${game.state.local.ward.get()} returns=${game.state.local.returns.get()} parted=${game.state.local.parted.get()}`);
  },
}));

definePoll<typeof pack>((_now, hardware) => ({
  trigger: hardware.read("button") > 0,
  battery: hardware.read("battery"),
}));
