import {
  definePackage, deviceClass, literal, run, local, neighborhood, environment, event, all, seconds,
  transaction, type CallbackOf, type CallbackApi,
} from "../authoring.js";

// JS callbacks on the partial-root runtime, using their whole api (tet/docs/callback-handlers.md#the-api); partial_js_tests'
// callbacks runs them on the runtime's mQuickJS.
export const base = deviceClass({
  name: "base", singleton: true,
  state: { claims: local.number({ min: 0, max: 1000 }, 0), found: environment.Flag(), total: environment.GCounter() },
});
base.timelineEvent("announce", { amount: event.u32(0, 50) });
// The root's rule for a request: a callback that sends a timeline event, only past a threshold.
const claims = base.request("claim", { amount: event.u32(0, 100), parts: event.list(2, event.u32(0, 9)) });
base.on(claims, run(({ local, inputs, api }) => {
  local.claims += inputs.amount;
  // The root may read an environment field: it records what it read.
  if (local.claims >= 100 || api.read.total() >= 500) api.send.announce({ amount: local.claims });
}));

export const stall = deviceClass({
  name: "stall",
  state: { open: neighborhood.number({ min: 0, max: 1 }, 1), till: local.number({ min: 0, max: 100 }, 0) },
});
export const player = deviceClass({
  name: "player",
  params: { spare: literal.number(10) },
  state: {
    gold: local.number({ min: 0, max: 50 }, 20),
    alarms: local.number({ min: 0, max: 9 }, 0),
    partner: local.device(),
  },
});
const stand = stall.near;
export const sale = transaction("sale", {
  initiator: player, responder: stall, onPart: "loss", giveUpAfter: seconds(30), data: { tip: event.u32(0, 9) },
});
sale.move(player.state.gold, stall.state.till, 5);
sale.onSettled(run(({ local, inputs, api }) => { if (inputs.tip > 0) local.partner = api.counterpart; }));
sale.respond(stall.state.open.atLeast(1));

const points = { amount: event.u32(0, 200) };
player.on("unknown", run(({ api }) => { api.send["no" + "where"](); }));
// Two requests from one event, with numbers the api clamps and rounds down, and an LVar after another one.
const claimed = player.input("claim", points);
const claim: CallbackOf<typeof player, typeof claimed> = ({ local, inputs, api }) => {
  api.send.claim({ amount: inputs.amount, parts: [1.9, 12] });
  if (inputs.amount > 100) {
    api.send.claim({ amount: 1, parts: [0, 0] });
    local.gold = 0;
  }
};
player.on(claimed, run(claim));
player.on(player.input("score", points), run(({ inputs, api }) => {
  api.raise.found();
  api.add.total(inputs.amount);
  api.add.total(1);
}));
// The api is an ordinary object, which a helper can take.
const alarmIn = (api: CallbackApi, ms: number) => api.timers.alarm.start(ms);
player.on(player.input("arm", points), run(({ inputs, api }) => {
  if (inputs.amount) alarmIn(api, inputs.amount * 100);
  else api.timers.alarm.cancel();
}));
player.on(player.timer("alarm"), run(({ local }) => { local.alarms += 1; }));
player.on("buy", run(({ local, params, api }) => {
  if (local.gold > params.spare) api.start.sale({ tip: 99 });
})).precondition(all(stand, player.state.gold.atLeast(5)));
// What the neighbor advertises, the device's own id and the event's game time.
player.on("look", run(({ local, neighbor, api }) => {
  if (neighbor.state.open && neighbor.id !== api.self) local.alarms = api.time / 1000;
})).precondition(stand);
player.on("twice", run(({ api }) => {
  for (let i = 0; i < 2; ++i) api.start.sale({ tip: 1 });
})).precondition(stand);
player.on(player.input("wrong", points), run(({ api }) => {
  const data: any = { amount: 1 };
  api.send.claim(data);
}));

export default definePackage({ root: "partial", classes: [base, player, stall] });
