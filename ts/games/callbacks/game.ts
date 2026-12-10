import { definePackage, DeviceClass, run, object, local, event, type CallbackOf } from "../authoring.js";
import { price, tax } from "./prices.js";

// JS callbacks as actions and guards, with library code (tet/docs/callback-handlers.md); bayou_js_tests'
// callbacks::run runs them on the runtime's mQuickJS, and callbacks.test.ts checks what the build does with them.
export const player = new DeviceClass("player", {
  state: object({
    gold: local.number({ min: 0, max: 1000 }, 100),
    items: local.number({ min: 0, max: 10 }, 0),
    spent: local.number({ min: 0, max: 60000 }, 0),
  }),
});

const BONUS_ROUNDS = 2;
const order = event.capture({ item: event.u32(0, 255), count: event.u32(1, 5) });
const cost = (item: number, count: number) => (price(item) + tax(price(item))) * count;

// A callback guard reads the state before the event; what a callback action writes is clamped.
const buy: CallbackOf<typeof player, typeof order> = ({ local, inputs }) => {
  const paid = cost(inputs.item, inputs.count);
  local.gold -= paid;
  local.items += inputs.count;
  local.spent += paid;
};
// Under remoteReconciliation "always" every event declares a merge action; each here is its action again.
player.registerEvent("buy", order, run(({ local, inputs }) => local.gold >= cost(inputs.item, inputs.count)), run(buy), run(buy));

// A callback that reads its own writes, in a loop.
const bonus: CallbackOf<typeof player> = ({ local }) => {
  local.items -= 1;
  for (let round = 0; round < BONUS_ROUNDS; ++round) local.gold += 50;
};
player.registerEvent("bonus", player.state.items.atLeast(1), run(bonus), run(bonus));

// A callback that throws stops the game with the hard error Logic, on every device alike.
const broken: CallbackOf<typeof player> = ({ local }) => {
  if (local.gold >= 0) throw new Error("broken on purpose");
};
player.registerEvent("broken", player.state.gold.atLeast(0), run(broken), run(broken));

export default definePackage({
  root: "full",
  // bayou_js_tests runs its payloads on a Bayou history, as the widths example does.
  remoteReconciliation: "always",
  classes: [player],
});
