import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";

// Device type "generic". `now` is the device's clock; game.time is the game time this device knows.
defineAdapter<typeof player>(game => {
  // Device-adapter-local UI state: it lasts for the session on this device and is never replicated.
  let presses = 0;
  let pressed = 0;
  function press(now: number): void {
    presses += 1;
    pressed = now;
  }

  return {
    on: {
      open(now) {
        press(now);
        return game.events.open();
      },
      score(now) {
        press(now);
        return game.events.score(3);
      },
    },
    render(paused, now) {
      return `${paused ? "paused " : ""}t=${game.time.get()} now=${now} presses=${presses} since=${now - pressed} ` +
        `opened=${game.state.opened.get()} score=${game.state.score.get()}`;
    },
  };
});
