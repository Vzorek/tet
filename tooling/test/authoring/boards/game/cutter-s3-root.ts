import { defineAdapter, definePoll } from "./authoring.js";
import type { cutter, game } from "./game.js";

// An s3-root that is not the root: `in tap` on its console.
defineAdapter<[typeof cutter, typeof game], "s3-root">(game => ({
  on: { tap: () => game.events.cut() },
  render: (_event, api) => api.text(`pile=${game.state.global.pile.get()} cuts=${game.state.local.cuts.get()}`),
}));

definePoll<typeof cutter>(() => ({ card: false }));
