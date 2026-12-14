import { defineAdapter } from "../authoring.js";
import type { panel } from "./game.js";

// The bench console (devices/semaphore): `tap` taps, `light` toggles the light. The output is JSON for bench scripts.
defineAdapter<typeof panel>(game => ({
  on: {
    tap: () => game.events.tap(),
    light: () => game.state.lit.get() ? game.events.off() : game.events.on(),
  },
  render(_event, api) {
    const paused = game.paused.get();
    api.text(JSON.stringify({ paused, taps: game.state.taps.get(), heard: game.state.heard.get(),
      lit: game.state.lit.get(), near: game.state.near.get() }));
  },
}));
