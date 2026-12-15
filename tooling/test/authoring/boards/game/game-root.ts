import { defineAdapter } from "./authoring.js";
import type { game } from "./game.js";

// The root, an s3-root, whose one button is on its console: `in tap`.
defineAdapter<typeof game>(game => ({
  on: { tap: () => game.events.storm() },
  render: (_event, api) => api.text(`pile=${game.state.global.pile.get()} storm=${game.lasting.storm.active() ? 1 : 0}`),
}));
