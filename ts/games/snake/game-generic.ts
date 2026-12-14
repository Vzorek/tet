import { defineAdapter } from "../authoring.js";
import type { game } from "./game.js";
import { cells } from "./picture.js";

// Studio's simulator and `tet test`: the Logic board's buttons by name (`up`, `right`, `down`, `left`, `enter`). The
// screen draws the game's state as text, the 10×10 then a line: `@` the head, `o` the body, `*` the food, `x` the snake
// once the round is over; then the round's state, the score, and the body's cells (tail first) and the food's, as the
// game's state holds them.
defineAdapter<typeof game>(game => ({
  on: {
    up: () => game.events.up(), right: () => game.events.right(),
    down: () => game.events.down(), left: () => game.events.left(),
    enter: () => game.events.start(),
  },
  render(_event, api) {
    const paused = game.paused.get();
    const body = cells(game.state.local.body);
    const playing = game.state.local.playing.get();
    const rounds = game.state.local.rounds.get();
    let text = "";
    for (let cell = 0; cell < 100; cell++) {
      const at = body.indexOf(cell);
      text += rounds === 0 ? "." : at === body.length - 1 ? (playing ? "@" : "x") : at >= 0 ? (playing ? "o" : "x")
        : playing && cell === game.state.local.food.get() ? "*" : ".";
      if (cell % 10 === 9) text += "\n";
    }
    const state = paused ? "paused" : playing ? "playing" : rounds ? "over" : "ready";
    api.text(text + state + " score " + game.state.local.score.get() + " best " + game.state.local.best.get() +
      " body " + body.join(",") + " food " + game.state.local.food.get());
  },
}));
