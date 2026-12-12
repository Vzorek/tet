import { all, definePackage, deviceClass, runtime, number, defineGame } from "../authoring.js";

// A roll call: each member says whether it is up, and stands up or sits down only while the count of those up allows it
// (docs/state.md#other-devices). The root tests each count again.

/** The most that may be up, and the fewest, which the organizer may change during the game. */
export const game = defineGame({ params: {
  most: runtime.number({ min: 0, max: 1000 }, 1000),
  fewest: runtime.number({ min: 0, max: 1000 }, 0),
} });

export const member = deviceClass({ name: "member", state: { global: { up: number({ min: 0, max: 1 }, 0) } } });
const up = member.state.global.up;
const standing = member.all.where(up.atLeast(1)).count();
member.on("rise", up.set(1)).precondition(all(up.is(0), standing.atMost(game.params.most)));
member.on("sit", up.set(0)).precondition(all(up.is(1), standing.atLeast(game.params.fewest)));

export default definePackage({
  root: "full",
  classes: [member],
  adapters: { member: { generic: "./member-generic.ts" } },
});
