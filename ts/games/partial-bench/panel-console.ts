import { defineAdapter } from "../authoring.js";
import type { panel, game } from "./game.js";

// The bench console (devices/semaphore): `tap` taps, `light` toggles the light. The output is JSON for bench scripts.
defineAdapter<[typeof panel, typeof game]>(game => ({
  on: {
    tap: () => game.events.tap(),
    light: () => game.state.neighborhood.lit.get() ? game.events.off() : game.events.on(),
  },
  render(_event, api) {
    const paused = game.paused.get();
    api.text(JSON.stringify({ paused, taps: game.state.global.taps.get(), heard: game.state.local.heard.get(),
      lit: game.state.neighborhood.lit.get(), near: game.state.local.near.get() }));
  },
}));
