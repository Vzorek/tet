import { defineAdapter } from "../../../ts/games/authoring.js";
import type { player } from "./storm.js";

// Device type "generic": shows the storms it has seen.
defineAdapter<typeof player>(game => ({
  on: {},
  render(_event, api) { api.text(`seen=${game.state.local.seen.get()}`); },
}));
