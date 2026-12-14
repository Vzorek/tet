import { defineAdapter, definePoll } from "../authoring.js";
import type { pack } from "./game.js";
import { charge } from "./semaphore-screen.js";

// A semaphore (devices/semaphore) carried by a player: either button held fires the beam, as on the original, and the
// ticks do the rest. Its LEDs are its charge, as a bar: red, and while the beam fires the original's yellow-green
// (README.md, "On semaphores").
defineAdapter<typeof pack, "semaphore">(game => ({
  on: {},
  render(_event, api) {
    charge(api.leds, game.state.local.charge.get(), game.params.capacity.get(), game.state.neighborhood.beam.get() ? 0x4b6432 : 0xff0000);
  },
}));

definePoll<typeof pack>((_now, hardware) => ({ button: hardware.read("sw1") > 0 || hardware.read("sw2") > 0 }));
