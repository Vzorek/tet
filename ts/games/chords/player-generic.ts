import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";

// Device type "generic": a chord passes on its buttons; a strum, the same kind of hardware event, does not.
defineAdapter<typeof player>(game => ({
  on: {
    chord: (_now, { buttons }) => game.events.chord(buttons),
    strum: () => game.events.strum(),
  },
  render(_event, api) {
    api.text(`buttons=${game.state.buttons.get()} chords=${game.state.chords.get()} strums=${game.state.strums.get()}`);
  },
}));
