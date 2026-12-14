import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";

// The Logic boards, typed by their events: the left cross's chords pass on their buttons, bit 0 up to bit 4 enter; a
// click of the right cross's enter strums.
// The top strip shows the buttons held, from the left.
defineAdapter<typeof player, "logic">(game => ({
  on: {
    left_chord: (_now, { buttons }) => game.events.chord(buttons),
    right_enter_clicked: () => game.events.strum(),
  },
  render(_event, api) {
    for (let x = 0; x < 5; x++) api.status.set(x, game.state.local.buttons.get() & (1 << x) ? 0x00ff00 : 0);
  },
}));
