import { defineGame, deviceClass, event, number, seconds } from "../../../ts/games/authoring.js";

// A root whose own rules ask whether a lasting event is underway (docs/sessions.md#lasting-events), for
// node_loading_tests: a storm begins only while none is on, and a call counts only in one. `partial` and `full` are the
// same game under each kind of root.
export const game = defineGame({
  state: { local: { calls: number({ min: 0, max: 100 }, 0), storms: number({ min: 0, max: 100 }, 0) } },
});
const { calls, storms } = game.state.local;
export const storm = game.timelineEvent("storm", { zone: event.u32(0, 1) }, { lasts: seconds(2) });
game.on("storm", [storms.add(1), storm.send({ zone: 0 })]).precondition(storm.inactive());
game.on("call", calls.add(1)).precondition(storm.active());

export const player = deviceClass({ name: "player", state: { local: { seen: number({ min: 0, max: 100 }, 0) } } });
player.on(storm.start, player.state.local.seen.add(1));
