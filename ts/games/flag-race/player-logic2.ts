import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";

// A Logic board (devices/logic2): the left cross's middle button picks up the flag and, once carrying it, claims the
// win; the right one's scores. The top strip shows the team, the 10×10 white while carrying the flag, then the
// winner's colour.
const colours = ["#ff0000", "#0000ff"];

defineAdapter<typeof player>(game => ({
  on: {
    left_enter: () => game.state.carrying.get() ? game.events.claim() : game.events.pick(),
    right_enter: () => game.events.score(),
  },
  render(paused) {
    const display = game.state.finished.get() ? colours[game.state.winner.get()]
      : game.state.carrying.get() && !paused ? "#ffffff" : "#000000";
    return JSON.stringify({ status: colours[game.params.team.get()], display });
  },
}));
