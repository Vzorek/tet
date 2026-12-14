import type { Players } from "./schwi.js";

// A trucker drives their truck, a card, between the boxes. Each visit unloads the truck and loads it from the box's
// wares; at North the visit also buys a ware, if the box has one left and the truck room for it.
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
        player.present(truck, "North", "buy");
      } else {
        player.present(truck, "South");
      }
    },
  },
} satisfies Players;
