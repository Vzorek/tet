import { defineAdapter } from "../authoring.js";
import type { panel } from "./game.js";

// The bench console (tet/devices/semaphore): `tap` taps, `light` toggles the light. The output is JSON for bench scripts.
defineAdapter<typeof panel>(game => ({
  input(event) {
    if (event === "tap") return game.events.tap();
    if (event === "light") return game.state.lit.get() ? game.events.off() : game.events.on();
    return undefined;
  },
  render(paused) {
    return JSON.stringify({ paused, taps: game.state.taps.get(), heard: game.state.heard.get(),
      lit: game.state.lit.get(), near: game.state.near.get() });
  },
}));
