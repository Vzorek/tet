import { defineAdapter, definePoll } from "../authoring.js";
import type { pack } from "./game.js";

// Device type "generic": a button per event, and the hardware's "button" and "battery" readings as the pack's trigger
// and battery. Arriving, departing and the ticks are the runtime's, not a button's.
defineAdapter<typeof pack>(game => ({
  input(event) {
    switch (event) {
      case "draw": return game.events.draw();
      case "survey": return game.events.survey();
      case "check": return game.events.check();
      case "watch": return game.events.watch();
      default: return undefined;
    }
  },
  render() {
    return `charge=${game.state.charge.get()} beam=${game.state.beam.get()} shots=${game.state.shots.get()} ` +
      `docked=${game.state.docked.get()} undocked=${game.state.undocked.get()} station=${game.state.station.get()} ` +
      `best=${game.state.best.get()} cell=${game.state.cell.get()} shielded=${game.state.shielded.get()} ` +
      `ward=${game.state.ward.get()} returns=${game.state.returns.get()} parted=${game.state.parted.get()}`;
  },
}));

definePoll<typeof pack>((_now, hardware) => ({
  trigger: hardware.read("button") > 0,
  battery: hardware.read("battery"),
}));
