import { defineAdapter } from "../authoring.js";
import type { farm } from "./game.js";

// Device type "generic": a harvest button; shows the grain and whether a storm is on anywhere.
defineAdapter<typeof farm>(game => ({
  on: { harvest: () => game.events.harvest() },
  render(_event, api) { api.text(`grain=${game.state.local.grain.get()} storm=${game.lasting.storm.active() ? 1 : 0}`); },
}));
