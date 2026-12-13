import { defineAdapter, definePoll } from "../authoring.js";
import type { pack } from "./game.js";

// A semaphore (devices/semaphore) carried by a player: SW1 held fires the beam, and the ticks do the rest; SW2 does
// nothing (README.md, "On semaphores"). A semaphore prints what it shows, as text (docs/devices.md): the pack's screen of
// the rules.
defineAdapter<typeof pack, "semaphore">(game => ({
  on: {},
  render() {
    return `charge=${game.state.charge.get()} beam=${game.state.beam.get()}`;
  },
}));

definePoll<typeof pack>((_now, hardware) => ({ button: hardware.read("sw1") > 0 }));
