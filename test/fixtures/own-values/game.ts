import { all, Bounded, definePackage, defineGame, deviceClass, event, number } from "../../../ts/games/authoring.js";

// A device's own values that `all` reads (docs/state.md#other-devices), beside a value of the game, for
// shared_play_tests: a rise writes only the device's own value, a strike both, by a number of its local state.
export const game = defineGame({ state: { global: { taps: Bounded({ min: 0, max: 1000 }, 0) } } });
export const storm = game.timelineEvent("storm", { on: event.u32(0, 1) });
game.on("storm", storm.send({ on: 1 }));

export const member = deviceClass({
  name: "member",
  state: { local: { power: number({ min: 0, max: 100 }, 0) }, global: { up: number({ min: 0, max: 1 }, 0) } },
});
const { power } = member.state.local;
const { up } = member.state.global;
member.on("rise", up.set(1)).precondition(all(up.is(0), member.all.where(up.atLeast(1)).count().atMost(1000)));
member.on("train", power.add(1));
member.on("first", power.add(1)).precondition(power.atMost(0));
member.on("strike", [up.set(1), game.state.global.taps.add(power)]);
member.on(storm, power.set(0));

export default definePackage({
  root: "full",
  classes: [member],
  adapters: { member: { generic: "./member-generic.ts" } },
});
