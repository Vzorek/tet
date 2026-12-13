import { defineAdapter } from "../authoring.js";
import { display, show } from "./robodeck-screen.js";
import type { player } from "./game.js";

// A RoboDeck (devices/robodeck): BOOT picks up the flag and, once carrying it, claims the win; a press of the D-pad's
// up scores.
// A bar along the top of the panel shows the team; below it a flag in the team's colour while carrying it, then the
// whole panel in the winner's colour.
// One colour per team, up to the setup's eight, as on a Logic board (player-logic.ts).
const colours = [{ r: 255, g: 0, b: 0 }, { r: 0, g: 0, b: 255 }, { r: 0, g: 255, b: 0 }, { r: 255, g: 255, b: 0 },
  { r: 255, g: 0, b: 255 }, { r: 0, g: 255, b: 255 }, { r: 255, g: 128, b: 0 }, { r: 128, g: 0, b: 255 }];
const white = { r: 255, g: 255, b: 255 };

defineAdapter<typeof player>(game => ({
  on: {
    boot: () => game.state.carrying.get() ? game.events.claim() : game.events.pick(),
    up_pressed: () => game.events.score(),
  },
  render(paused) {
    const team = colours[game.params.team.get()];
    display.clear();

    if (game.state.finished.get()) {
      display.rect(0, 0, 64, 64, colours[game.state.winner.get()]);
    } else {
      display.rect(0, 0, 64, 6, team);
      if (game.state.carrying.get() && !paused) {
        display.rect(14, 14, 4, 44, white);
        display.rect(18, 14, 32, 20, team);
      }
    }
    return show();
  },
}));
