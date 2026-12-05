import { defineAdapter, definePoll } from "../authoring.js";
import type { pack } from "./game.js";

// Device type "generic": a button per event, and the hardware's "button" and "battery" readings as the pack's trigger
// and battery. The poll function shares no mutable variable with the adapter (tet/docs/neighborhood-interactions.md).
defineAdapter<typeof pack>(game => ({
  input(event) {
    switch (event) {
      case "check": return game.events.check();
      case "alarm": return game.events.alarm();
      case "buy": return game.events.buy();
      default: return undefined;
    }
  },
  render() {
    return `charge=${game.state.charge.get()} beam=${game.state.beam.get()} shots=${game.state.shots.get()} ` +
      `cell=${game.state.cell.get()} shielded=${game.state.shielded.get()} points=${game.state.points.get()} ` +
      `trapped=${game.state.trapped.get()} busted=${game.state.busted.get()}`;
  },
}));

definePoll<typeof pack>((_now, hardware) => ({
  trigger: hardware.read("button") > 0,
  battery: hardware.read("battery"),
}));
