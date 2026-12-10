import { defineAdapter } from "../authoring.js";
import type { portal } from "./game.js";

// Device type "generic": the event `button` cycles the colour. The render stands for the spiral, its brightness the
// energy; a closed portal is dark.
defineAdapter<typeof portal>(game => ({
  on: { button: () => game.state.hue.get() >= 4 ? game.events.wrap() : game.events.next() },
  render() {
    const energy = game.state.energy.get();
    return `${energy > 0 ? "open" : "closed"} energy=${energy} boost=${game.state.boost.get()} hue=${game.state.hue.get()}`;
  },
}));
