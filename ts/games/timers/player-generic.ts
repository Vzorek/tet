import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";

// Device type "generic". game.time is the game time this device knows. What the screen counts, the presses and the ms
// since the last, is the render's context: it lasts for the run on this device and is never replicated.
defineAdapter<typeof player>(game => ({
  context: { presses: 0, since: 0, pressed: false },
  on: {
    open(_now, _parameters, ctx) {
      ctx.presses += 1;
      ctx.pressed = true;
      return game.events.open();
    },
    score(_now, _parameters, ctx) {
      ctx.presses += 1;
      ctx.pressed = true;
      return game.events.score(3);
    },
  },
  // A press renders at once ("changed"), so `since` counts from it; between presses it grows by the frames, one a second.
  render(_event, api, ctx, dt) {
    ctx.since = ctx.pressed ? 0 : ctx.since + dt;
    ctx.pressed = false;
    api.text(`${game.paused.get() ? "paused " : ""}t=${game.time.get()} presses=${ctx.presses} since=${ctx.since} ` +
      `opened=${game.state.global.opened.get()} score=${game.state.global.score.get()}`);
    return 1000;
  },
}));
