import { definePackage, deviceClass, invariant, total, exactlyOne, conserved, number } from "../authoring.js";

// Game invariants under a full root (docs/rules.md), for
// full_final_schwi_tests: a player's ectoplasm is local and its score global; one token goes round, taken and dropped,
// that exactly one player should hold. The root warns when a player holds too much ectoplasm (per device), when the
// players' scores add up past 4 (an aggregate), when the token is held by none or two (escrow), and when a player's
// score is above its ectoplasm (a function of the whole game). Gems never change, so they are conserved; with them and
// four other fields a player has eight, for the check at scale (`invariants_at_scale`). The build warns that the token
// is held by none at the start and that take and drop change its holder alone (GAME1035): that is the fixture's point,
// so the warnings are quieted.

export const player = deviceClass({
  name: "player",
  state: {
    local: {
      ecto: number({ min: 0, max: 100 }, 0),
      token: number({ min: 0, max: 1 }, 0),
      gems: number({ min: 0, max: 9 }, 2),
      keys: number({ min: 0, max: 9 }, 0),
      lives: number({ min: 0, max: 9 }, 3),
      team: number({ min: 0, max: 9 }, 1),
    },
    global: {
      score: number({ min: 0, max: 1000 }, 0),
      rank: number({ min: 0, max: 9 }, 0),
    },
  },
});

player.on("bust", [player.state.local.ecto.add(1), player.state.global.score.add(1)]).precondition(player.state.local.ecto.atMost(99));
player.on("take", player.state.local.token.set(1)).precondition(player.state.local.token.atMost(0)); // tet-ignore GAME1035 breaks "one token" on purpose
player.on("drop", player.state.local.token.set(0)).precondition(player.state.local.token.atLeast(1)); // tet-ignore GAME1035 breaks "one token" on purpose
player.invariant("ectoplasm at most 3", state => state.ecto <= 3);

export default definePackage({
  root: "full",
  classes: [player],
  adapters: { player: { generic: "./player-generic.ts" } },
  invariants: [
    invariant("one token", exactlyOne(player.state.local.token)), // tet-ignore GAME1035 no token at the start, on purpose
    invariant("score in play", total(player.state.global.score).atMost(4)),
    invariant("gems conserved", conserved(player.state.local.gems)),
    invariant("score follows ectoplasm", game => game.player.every(({ state }) => state.score <= state.ecto)),
  ],
});
