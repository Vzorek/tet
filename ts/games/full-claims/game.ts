import { definePackage, DeviceClass, object, local, environment, event, all, guards } from "../authoring.js";

// A game with a full root and a root class (tet/docs/partial-root-games.md#timeline-events-in-games-with-a-full-root). A player device's claim
// is a stable event of its own history that adds to the `claims` LVar. The organizer calls a round at the referee with a
// root event, which reads that LVar: once the player devices have claimed three times in all, each call counts a round and
// pushes a timeline event every device. Each device's reaction to the timeline event is an operation of its own history. A game with a full root has no
// requests: they are partial-root only. remoteReconciliation is "always": the game covers a root class
// beside Bayou histories, which only "always" keeps (tet/docs/neighborhood-interactions.md#remote-reconciliation).
export const referee = new DeviceClass("referee", {
  state: object({
    claims: environment.GCounter(),
    rounds: local.number({ min: 0, max: 1000 }, 0),
  }),
}, { singleton: true });

export const round = referee.timelineEvent("round", { n: event.u32(0, 1000) });
referee.registerEvent("call", all(referee.state.claims.atLeast(3), referee.state.rounds.atMost(999)),
  [referee.state.rounds.add(1), round.push({ n: referee.state.rounds })]);

export const player = new DeviceClass("player", {
  state: object({
    heard: local.number({ min: 0, max: 1000 }, 0),
    last: local.number({ min: 0, max: 1000 }, 0),
    path: local.stack(2, { max: 9 }),
  }),
});

player.registerEvent("claim", referee.state.claims.add(1));
// Nothing appends to `path`: the first guard reads past its size, so it is false and the next arm runs.
player.on(round, guards(
  [player.state.path.last().is(9), player.state.heard.set(0)],
  [player.state.heard.atMost(999), [player.state.heard.add(1), player.state.last.set(round.data.n)]]));

export default definePackage({ classes: [referee, player], root: "full", remoteReconciliation: "always",
  adapters: { player: { generic: "./player-generic.ts" }, referee: { generic: "./referee-generic.ts" } } });
