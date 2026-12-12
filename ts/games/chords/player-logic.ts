import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";
import { display, show } from "../../../devices/logic/screen.js";

// The Logic boards, typed by their events: the left cross's chords pass on their buttons, bit 0 up to bit 4 enter; a
// click of the right cross's enter strums.
defineAdapter<typeof player, "logic">(game => ({
  on: {
    left_chord: (_now, { buttons }) => game.events.chord(buttons),
    right_enter_clicked: () => game.events.strum(),
  },
  render() {
    display.clear();
    for (let x = 0; x < 5; x++) {
      if (game.state.buttons.get() & (1 << x)) display.set(x, 0, { r: 0, g: 255, b: 0 });
    }
    return show();
  },
}));
