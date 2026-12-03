import { defineAdapter } from "../authoring.js";
import type { sensor } from "./game.js";

// Host "generic" hardware only, so a console board cannot play this class.
defineAdapter<typeof sensor>(game => ({
  input(event) {
    return event === "ping" ? game.events.ping() : undefined;
  },
  render() {
    return `${game.state.pings.get()}`;
  },
}));
