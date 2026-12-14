import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";

// A RoboDeck (devices/robodeck): BOOT picks up the flag and, once carrying it, claims the win; a press of the D-pad's
// up scores.
// A bar along the top of the panel shows the team; below it a flag in the team's colour while carrying it, then the
// whole panel in the winner's colour.
// One colour per team, up to the setup's eight, as on a Logic board (player-logic.ts).
const colours = [0xff0000, 0x0000ff, 0x00ff00, 0xffff00, 0xff00ff, 0x00ffff, 0xff8000, 0x8000ff];
const white = 0xffffff;

defineAdapter<typeof player, "robodeck">(game => ({
  on: {
    boot: () => game.state.neighborhood.carrying.get() ? game.events.claim() : game.events.pick(),
    up_pressed: () => game.events.score(),
  },
  render(_event, api) {
    const paused = game.paused.get();
    const team = colours[game.params.team.get()];
    if (game.state.local.finished.get()) {
      api.panel.fill(colours[game.state.local.winner.get()]);
    } else {
      api.panel.fill(0);
      api.panel.rect(0, 0, 64, 6, team);
      if (game.state.neighborhood.carrying.get() && !paused) {
        api.panel.rect(14, 14, 4, 44, white);
        api.panel.rect(18, 14, 32, 20, team);
      }
    }
  },
}));
