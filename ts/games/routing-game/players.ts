import type { Player, Players } from "./schwi.js";

// A driver shuttles their truck between two linked routers and holds it to each: it loads where the router makes its
// colour, and unloads where a router takes it.
const shuttle = (from: string, to: string) => ({
  objectives: {
    [from]: { position: from, dwellSeconds: { min: 2, max: 4 }, transitions: { [to]: 1 } },
    [to]: { position: to, dwellSeconds: { min: 2, max: 4 }, transitions: { [from]: 1 } },
  },
  speed: { min: 1.5, max: 2.5 },
  onObjectiveReached(player: Player, router: string) {
    player.present(player.cards[0], router);
  },
});

export default {
  blueDriver: shuttle("A", "B"),
  redDriver: shuttle("B", "C"),
} satisfies Players;
