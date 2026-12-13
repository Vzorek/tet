import type { Players } from "./schwi.js";

// A trucker drives their truck, a card, between the boxes: at North they load cargo and buy a ware, at South they
// unload, and South takes the ware as the truck docks.
const box = (name: string, next: string) => ({
  position: name, dwellSeconds: { min: 2, max: 4 }, transitions: { [next]: 1 },
});

export default {
  trucker: {
    objectives: { north: box("North", "south"), south: box("South", "north") },
    speed: { min: 1.5, max: 2.5 },
    onObjectiveReached(player, place) {
      const [truck] = player.cards;

      if (place === "north") {
        player.present(truck, "North", "load");
        player.present(truck, "North", "buy");
      } else {
        player.present(truck, "South", "unload");
      }
    },
  },
} satisfies Players;
