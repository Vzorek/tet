import { definePackage, deviceClass, event, all, guards, number, stack, Sum, defineGame } from "../authoring.js";

// A game with a full root and a root class (docs/full-root.md). A player device's claim
// is a stable event of its own history that adds to the `claims` of the game. The organizer calls a round with an
// event of the game, which reads them: once the player devices have claimed three times in all, each call counts a round and
// pushes a timeline event every device. Each device's reaction to the timeline event is an operation of its own history. A game with a full root has no
// requests: they are partial-root only. corrections is "liveCorrections": the game covers a root class
// beside Bayou histories, which only "liveCorrections" keeps (docs/state.md).
export const game = defineGame({
  state: {
    local: { rounds: number({ min: 0, max: 1000 }, 0) },
    global: { claims: Sum() },
  },
});

export const round = game.timelineEvent("round", { n: event.u32(0, 1000) });
game.on("call", [game.state.local.rounds.add(1), round.send({ n: game.state.local.rounds })])
  .precondition(all(game.state.global.claims.atLeast(3), game.state.local.rounds.atMost(999)));

export const player = deviceClass({
  name: "player",
  state: { local: {
    heard: number({ min: 0, max: 1000 }, 0),
    last: number({ min: 0, max: 1000 }, 0),
    path: stack(2, { max: 9 }),
  } },
});

player.on("claim", game.state.global.claims.add(1));
// Nothing appends to `path`: the first guard reads past its size, so it is false and the next arm runs.
player.on(round, guards()
  .when(player.state.local.path.last().is(9), player.state.local.heard.set(0))
  .when(player.state.local.heard.atMost(999), [player.state.local.heard.add(1), player.state.local.last.set(round.data.n)]));

export default definePackage({ classes: [player], root: "full", corrections: "liveCorrections",
  adapters: { player: { generic: "./player-generic.ts" }, game: { generic: "./game-generic.ts" } } });
