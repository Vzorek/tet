import { defineAdapter, definePoll } from "./authoring.js";
import type { cutter, game } from "./game.js";

defineAdapter<[typeof cutter, typeof game]>(game => ({
  on: { tap: () => game.events.cut() },
  render: (_event, api) => api.text(`pile=${game.state.global.pile.get()} cuts=${game.state.local.cuts.get()}`),
}));

definePoll<typeof cutter>(() => ({ card: false }));
