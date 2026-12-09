import {
  definePackage, DeviceClass, object, local, neighborhood, environment, event, neighbor, present, all, sequence, seconds,
  transaction,
} from "../authoring.js";

// A test game for transactions whose giving fields the holders' own rules also change
// (tet/docs/neighborhood-interactions.md#the-transaction-protocol), used by partial_transaction_tests. A trader swaps 2
// coins for 1 of a stall's goods (`swap`, doubling) and sells 2 gold for 1 of its gems (`sell`, loss): legs both ways
// in both modes. Each side's own events add to and take from the fields it gives, counting what they did, so a test
// can count every unit; the trader's `drip` tick takes coins with a clamp while it leaks, its `pour` tick adds goods with
// a clamp while tapped. A `tip` (loss) moves as many coins as its data word says, which the offer carries.
export const hub = new DeviceClass("hub", {
  state: object({ trades: environment.GCounter() }),
}, { singleton: true });

export const stall = new DeviceClass("stall", {
  state: object({
    open: neighborhood.number({ min: 0, max: 1 }, 1),
    coins: local.number({ min: 0, max: 1000 }, 0),
    gold: local.number({ min: 0, max: 1000 }, 0),
    goods: local.number({ min: 0, max: 20 }, 10),
    gems: local.number({ min: 0, max: 20 }, 10),
    made: local.number({ min: 0, max: 1_000_000 }, 0),
    used: local.number({ min: 0, max: 1_000_000 }, 0),
  }),
});
stall.registerEvent("make", all(stall.state.goods.atMost(19), stall.state.gems.atMost(19)),
  sequence(stall.state.goods.add(1), stall.state.gems.add(1), stall.state.made.add(1)));
stall.registerEvent("use", all(stall.state.goods.atLeast(1), stall.state.gems.atLeast(1)),
  sequence(stall.state.goods.subtract(1), stall.state.gems.subtract(1), stall.state.used.add(1)));

export const trader = new DeviceClass("trader", {
  state: object({
    coins: local.number({ min: 0, max: 20 }, 10),
    gold: local.number({ min: 0, max: 20 }, 10),
    goods: local.number({ min: 0, max: 1000 }, 0),
    gems: local.number({ min: 0, max: 1000 }, 0),
    earned: local.number({ min: 0, max: 1_000_000 }, 0),
    spent: local.number({ min: 0, max: 1_000_000 }, 0),
    leaking: local.number({ min: 0, max: 1 }, 0),
    tapped: local.number({ min: 0, max: 1 }, 0),
  }),
});
trader.registerEvent("earn", all(trader.state.coins.atMost(19), trader.state.gold.atMost(19)),
  sequence(trader.state.coins.add(1), trader.state.gold.add(1), trader.state.earned.add(1)));
trader.registerEvent("spend", all(trader.state.coins.atLeast(1), trader.state.gold.atLeast(1)),
  sequence(trader.state.coins.subtract(1), trader.state.gold.subtract(1), trader.state.spent.add(1)));
trader.registerEvent("leak", trader.state.leaking.atMost(0), trader.state.leaking.set(1));
trader.registerEvent("seal", trader.state.leaking.atLeast(1), trader.state.leaking.set(0));
trader.tick("drip", seconds(1), trader.state.leaking.atLeast(1), trader.state.coins.subtractClamped(3));
trader.registerEvent("tap", trader.state.tapped.atMost(0), trader.state.tapped.set(1));
trader.registerEvent("untap", trader.state.tapped.atLeast(1), trader.state.tapped.set(0));
trader.tick("pour", seconds(1), trader.state.tapped.atLeast(1), trader.state.goods.addClamped(300));

export const swap = transaction("swap", { initiator: trader, responder: stall, onPart: "doubling" });
swap.move(trader.state.coins, stall.state.coins, 2);
swap.move(stall.state.goods, trader.state.goods, 1);
swap.respond(stall.state.open.atLeast(1));

export const sell = transaction("sell", { initiator: trader, responder: stall, onPart: "loss" });
sell.move(trader.state.gold, stall.state.gold, 2);
sell.move(stall.state.gems, trader.state.gems, 1);
sell.respond(stall.state.open.atLeast(1));

export const tip = transaction("tip", { initiator: trader, responder: stall, onPart: "loss",
  data: { coins: event.u32(1, 5) } });
tip.move(trader.state.coins, stall.state.coins, tip.data.coins);
tip.respond(stall.state.open.atLeast(1));

const counter = neighbor(stall, { range: "near", where: stall.state.open.atLeast(1) });
trader.registerEvent("swap", counter, all(present(counter), trader.state.coins.atLeast(2)), swap.start(counter));
trader.registerEvent("sell", counter, all(present(counter), trader.state.gold.atLeast(2)), sell.start(counter));
trader.registerEvent("tip", counter, all(present(counter), trader.state.coins.atLeast(3)), tip.start(counter, { coins: 3 }));

export default definePackage({ classes: [hub, stall, trader], root: "partial",
  neighborhood: {
    advertiseEvery: seconds(1), leaveAfter: seconds(4),
    distance: { generic: { touch: -34, near: -42 } },
  },
  adapters: { stall: { generic: "./stall-generic.ts" }, trader: { generic: "./trader-generic.ts" } } });
