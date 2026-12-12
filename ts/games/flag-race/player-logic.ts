import { defineAdapter } from "../authoring.js";
import { display, show, status } from "../../../devices/logic/screen.js";
import type { player } from "./game.js";

// A Logic board of either version (`logic` in game.ts; devices/logic): a press of the left cross's middle button picks
// up the flag and, once carrying it, claims the win; of the right one's scores. The top strip shows the team; the 10×10 draws a flag in
// the team's colour while carrying it, then fills with the winner's colour.
// One colour per team, up to the setup's eight.
const colours = [{ r: 255, g: 0, b: 0 }, { r: 0, g: 0, b: 255 }, { r: 0, g: 255, b: 0 }, { r: 255, g: 255, b: 0 },
  { r: 255, g: 0, b: 255 }, { r: 0, g: 255, b: 255 }, { r: 255, g: 128, b: 0 }, { r: 128, g: 0, b: 255 }];
const white = { r: 255, g: 255, b: 255 };

defineAdapter<typeof player>(game => ({
  on: {
    left_enter_pressed: () => game.state.carrying.get() ? game.events.claim() : game.events.pick(),
    right_enter_pressed: () => game.events.score(),
  },
  render(paused) {
    const team = colours[game.params.team.get()];
    for (let i = 0; i < 5; i++) status.set(i, team);
    display.clear();

    if (game.state.finished.get()) {
      for (let y = 0; y < 10; y++)
        for (let x = 0; x < 10; x++) display.set(x, y, colours[game.state.winner.get()]);
    } else if (game.state.carrying.get() && !paused) {
      for (let y = 1; y < 9; y++) display.set(2, y, white);
      for (let y = 1; y < 5; y++)
        for (let x = 3; x < 8; x++) display.set(x, y, team);
    }
    return show();
  },
}));
