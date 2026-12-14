import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";

// A Logic board of either version (`logic` in game.ts; devices/logic): a press of the left cross's middle button picks
// up the flag and, once carrying it, claims the win; of the right one's scores. The top strip shows the team; the 10×10 draws a flag in
// the team's colour while carrying it, then fills with the winner's colour.
// One colour per team, up to the setup's eight.
const colours = [0xff0000, 0x0000ff, 0x00ff00, 0xffff00, 0xff00ff, 0x00ffff, 0xff8000, 0x8000ff];
const white = 0xffffff;

defineAdapter<typeof player, "logic">(game => ({
  on: {
    left_enter_pressed: () => game.state.neighborhood.carrying.get() ? game.events.claim() : game.events.pick(),
    right_enter_pressed: () => game.events.score(),
  },
  render(_event, api) {
    const paused = game.paused.get();
    const team = colours[game.params.team.get()];
    api.status.fill(team);

    if (game.state.local.finished.get()) {
      api.display.fill(colours[game.state.local.winner.get()]);
    } else {
      api.display.fill(0);
      if (game.state.neighborhood.carrying.get() && !paused) {
        for (let y = 1; y < 9; y++) api.display.set(2, y, white);
        for (let y = 1; y < 5; y++)
          for (let x = 3; x < 8; x++) api.display.set(x, y, team);
      }
    }
  },
}));
