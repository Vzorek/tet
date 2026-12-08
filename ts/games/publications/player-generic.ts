import { defineAdapter } from "../authoring.js";
import type { player } from "./game.js";

// Device type "generic": each named button records its event.
defineAdapter<typeof player>(game => ({
  input(event) {
    switch (event) {
      case "ping": return game.events.ping();
      case "score": return game.events.score();
      case "trophy": return game.events.trophy();
      case "alarm": return game.events.alarm();
      case "siren": return game.events.siren();
      case "echo": return game.events.echo();
      default: return undefined;
    }
  },
  render() {
    return `${game.state.beacon.get()} ${game.state.score.get()}`;
  },
}));
