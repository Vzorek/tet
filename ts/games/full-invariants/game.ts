import {
  definePackage, deviceClass, local, global, invariant, total, exactlyOne, conserved,
} from "../authoring.js";

// Game invariants under a full root (tet/docs/neighborhood-interactions.md#game-invariants), for
// full_final_schwi_tests: a player's ectoplasm is local and its score global; one token goes round, taken and dropped,
// that exactly one player should hold. The root warns when a player holds too much ectoplasm (per device), when the
// players' scores add up past 4 (an aggregate), when the token is held by none or two (escrow), and when a player's
// score is above its ectoplasm (a function of the whole game). Gems never change, so they are conserved; with them and
// four other fields a player has eight, for the check at scale (`invariants_at_scale`).
export const house = deviceClass({
  name: "house", singleton: true,
  state: { lights: global.number({ min: 0, max: 1 }, 1) },
});

export const player = deviceClass({
  name: "player",
  state: {
    ecto: local.number({ min: 0, max: 100 }, 0),
    token: local.number({ min: 0, max: 1 }, 0),
    score: global.number({ min: 0, max: 1000 }, 0),
    gems: local.number({ min: 0, max: 9 }, 2),
    keys: local.number({ min: 0, max: 9 }, 0),
    lives: local.number({ min: 0, max: 9 }, 3),
    rank: global.number({ min: 0, max: 9 }, 0),
    team: local.number({ min: 0, max: 9 }, 1),
  },
});

player.on("bust", [player.state.ecto.add(1), player.state.score.add(1)]).precondition(player.state.ecto.atMost(99));
player.on("take", player.state.token.set(1)).precondition(player.state.token.atMost(0));
player.on("drop", player.state.token.set(0)).precondition(player.state.token.atLeast(1));
player.invariant("ectoplasm at most 3", state => state.ecto <= 3);

export default definePackage({
  root: "full",
  allowPause: true,
  pausedEvents: "discard",
  classes: [house, player],
  adapters: { player: { generic: "./player-generic.ts" } },
  invariants: [
    invariant("one token", exactlyOne(player.state.token)),
    invariant("score in play", total(player.state.score).atMost(4)),
    invariant("gems conserved", conserved(player.state.gems)),
    invariant("score follows ectoplasm", game => game.player.every(({ state }) => state.score <= state.ecto)),
  ],
});
