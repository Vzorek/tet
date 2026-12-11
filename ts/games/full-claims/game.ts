import { definePackage, deviceClass, event, all, guards, GCounter, number, stack } from "../authoring.js";

// A game with a full root and a root class (docs/full-root.md). A player device's claim
// is a stable event of its own history that adds to the `claims` LVar. The organizer calls a round at the referee with a
// root event, which reads that LVar: once the player devices have claimed three times in all, each call counts a round and
// pushes a timeline event every device. Each device's reaction to the timeline event is an operation of its own history. A game with a full root has no
// requests: they are partial-root only. remoteReconciliation is "always": the game covers a root class
// beside Bayou histories, which only "always" keeps (docs/state.md).
export const referee = deviceClass({
  name: "referee", singleton: true,
  state: {
    local: { rounds: number({ min: 0, max: 1000 }, 0) },
    environment: { claims: GCounter() },
  },
});

export const round = referee.timelineEvent("round", { n: event.u32(0, 1000) });
referee.on("call", [referee.state.local.rounds.add(1), round.send({ n: referee.state.local.rounds })])
  .precondition(all(referee.state.environment.claims.atLeast(3), referee.state.local.rounds.atMost(999)));

export const player = deviceClass({
  name: "player",
  state: { local: {
    heard: number({ min: 0, max: 1000 }, 0),
    last: number({ min: 0, max: 1000 }, 0),
    path: stack(2, { max: 9 }),
  } },
});

player.on("claim", referee.state.environment.claims.add(1));
// Nothing appends to `path`: the first guard reads past its size, so it is false and the next arm runs.
player.on(round, guards()
  .when(player.state.local.path.last().is(9), player.state.local.heard.set(0))
  .when(player.state.local.heard.atMost(999), [player.state.local.heard.add(1), player.state.local.last.set(round.data.n)]));

export default definePackage({ classes: [referee, player], root: "full", remoteReconciliation: "always",
  adapters: { player: { generic: "./player-generic.ts" }, referee: { generic: "./referee-generic.ts" } } });
