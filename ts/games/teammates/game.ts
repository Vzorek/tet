import { definePackage, deviceClass, all, number, transaction } from "../authoring.js";

// A test game for a transaction between two devices of one class (docs/rules.md), used by partial_transaction_tests:
// a player hands 5 gold to a teammate near it (`give`, assumeFailed). The one that starts it runs the request and counts what
// it gave; the other runs the response and counts what it got.
export const player = deviceClass({
  name: "player",
  state: {
    local: {
      gold: number({ min: 0, max: 20 }, 10),
      given: number({ min: 0, max: 99 }, 0),
      got: number({ min: 0, max: 99 }, 0),
    },
    neighborhood: { open: number({ min: 0, max: 1 }, 1) },
  },
});

player.on("give", transaction({ onPart: "assumeFailed" })
  .request(player.state.local.given.atMost(98), [player.state.local.gold.subtract(5), player.state.local.given.add(1)])
  .response(player.state.local.got.atMost(98), [player.state.local.gold.add(5), player.state.local.got.add(1)]))
  .precondition(all(player.near.where(player.state.neighborhood.open.atLeast(1)), player.state.local.gold.atLeast(5)));

export default definePackage({ root: "partial", classes: [player], adapters: { player: { generic: "./player-generic.ts" } } });
