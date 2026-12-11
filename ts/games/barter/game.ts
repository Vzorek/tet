import {
  definePackage, deviceClass, local, neighborhood, environment, all, seconds,
  run, transaction,
} from "../authoring.js";

// A test game for transactions whose giving fields the holders' own rules also change
// (tet/docs/neighborhood-interactions.md#the-transaction-protocol), used by partial_transaction_tests. A trader swaps 2
// coins for 1 of a stall's goods (`swap`, doubling) and sells 2 gold for 1 of its gems (`sell`, loss): legs both ways
// in both modes. Each side's own events add to and take from the fields it gives, counting what they did, so a test
// can count every unit; the trader's `drip` tick takes coins with a clamp while it leaks, its `pour` tick adds goods with
// a clamp while tapped. A `tip` (loss) moves as many coins as the trader's field says, which the offer carries.
export const hub = deviceClass({
  name: "hub", singleton: true,
  state: { trades: environment.GCounter() },
});

export const stall = deviceClass({
  name: "stall",
  state: {
    open: neighborhood.number({ min: 0, max: 1 }, 1),
    coins: local.number({ min: 0, max: 1000 }, 0),
    gold: local.number({ min: 0, max: 1000 }, 0),
    goods: local.number({ min: 0, max: 20 }, 10),
    gems: local.number({ min: 0, max: 20 }, 10),
    made: local.number({ min: 0, max: 1_000_000 }, 0),
    used: local.number({ min: 0, max: 1_000_000 }, 0),
  },
});
stall.on("make", [stall.state.goods.add(1), stall.state.gems.add(1), stall.state.made.add(1)])
  .precondition(all(stall.state.goods.atMost(19), stall.state.gems.atMost(19)));
stall.on("use", [stall.state.goods.subtract(1), stall.state.gems.subtract(1), stall.state.used.add(1)])
  .precondition(all(stall.state.goods.atLeast(1), stall.state.gems.atLeast(1)));

export const trader = deviceClass({
  name: "trader",
  state: {
    coins: local.number({ min: 0, max: 20 }, 10),
    gold: local.number({ min: 0, max: 20 }, 10),
    goods: local.number({ min: 0, max: 1000 }, 0),
    gems: local.number({ min: 0, max: 1000 }, 0),
    earned: local.number({ min: 0, max: 1_000_000 }, 0),
    spent: local.number({ min: 0, max: 1_000_000 }, 0),
    leaking: local.number({ min: 0, max: 1 }, 0),
    tapped: local.number({ min: 0, max: 1 }, 0),
    tip: local.number({ min: 1, max: 5 }, 3),
    refused: local.number({ min: 0, max: 99 }, 0),
    wealth: neighborhood.number({ min: 0, max: 20 }, 10),
    zbid: local.number({ min: 1, max: 9 }, 3),
    zwho: local.device(),
  },
});
trader.on("earn", [trader.state.coins.add(1), trader.state.gold.add(1), trader.state.earned.add(1)])
  .precondition(all(trader.state.coins.atMost(19), trader.state.gold.atMost(19)));
trader.on("spend", [trader.state.coins.subtract(1), trader.state.gold.subtract(1), trader.state.spent.add(1)])
  .precondition(all(trader.state.coins.atLeast(1), trader.state.gold.atLeast(1)));
trader.on("leak", trader.state.leaking.set(1)).precondition(trader.state.leaking.atMost(0));
trader.on("seal", trader.state.leaking.set(0)).precondition(trader.state.leaking.atLeast(1));
trader.every(seconds(1), trader.state.coins.subtractClamped(3)).precondition(trader.state.leaking.atLeast(1));
trader.on("tap", trader.state.tapped.set(1)).precondition(trader.state.tapped.atMost(0));
trader.on("untap", trader.state.tapped.set(0)).precondition(trader.state.tapped.atLeast(1));
trader.every(seconds(1), trader.state.goods.addClamped(300)).precondition(trader.state.tapped.atLeast(1));

const counter = stall.near.where(stall.state.open.atLeast(1));
const open = stall.state.open.atLeast(1);
trader.on("swap", transaction({ onPart: "doubling" })
  .move(trader.state.coins, stall.state.coins, 2)
  .move(stall.state.goods, trader.state.goods, 1)
  .response(open, []))
  .precondition(all(counter, trader.state.coins.atLeast(2)));
trader.on("sell", transaction({ onPart: "loss" })
  .move(trader.state.gold, stall.state.gold, 2)
  .move(stall.state.gems, trader.state.gems, 1)
  .response(open, []))
  .precondition(all(counter, trader.state.gold.atLeast(2)));
trader.on("tip", transaction({ onPart: "loss" })
  .move(trader.state.coins, stall.state.coins, trader.state.tip)
  .response(open, []))
  .precondition(all(counter, trader.state.coins.atLeast(3)));

// The same trade as `swap` in two halves, each side changing its own fields alone, in both modes; what did not come
// about is counted.
const halves = (onPart: "loss" | "doubling") => transaction({ onPart })
  .request(trader.state.coins.atLeast(2), [trader.state.coins.subtract(2), trader.state.goods.add(1)])
  .response(open, [stall.state.coins.add(2), stall.state.goods.subtract(1)])
  .error(trader.state.refused.add(1));
trader.on("vend", halves("loss")).precondition(counter);
trader.on("ward", halves("doubling")).precondition(counter);
// A request that is a callback: 15 coins once the stall agrees, refused at once when they do not fit.
trader.on("zap", transaction({ onPart: "loss" }).request(run(() => true), run(({ local }) => { local.coins += 15; })))
  .precondition(counter);
// Every way to pay, each held back whole until the stall agrees: an advertised number, a clamped change, a callback.
const paid = stall.state.made.add(5);
trader.on("pay", transaction({ onPart: "loss" }).request(trader.state.wealth.subtract(5)).response(open, paid)).precondition(counter);
trader.on("clip", transaction({ onPart: "loss" })
  .request([trader.state.coins.subtractClamped(5), trader.state.goods.add(1)]).response(open, paid)).precondition(counter);
trader.on("coax", transaction({ onPart: "loss" })
  .request(run(() => true), run(({ local }) => { if (local.coins >= 5) local.coins -= 5; })).response(open, paid)).precondition(counter);
// A move from the stall, so that its half too is held back until the trader confirms.
trader.on("mix", transaction({ onPart: "loss" })
  .move(stall.state.gems, trader.state.gems, 1)
  .request(trader.state.goods.add(5)).response(open, stall.state.goods.subtract(5))).precondition(counter);
// No move, and a value the response reads, which another step of the rule changes: both halves read what it left.
trader.on("zbid", [trader.state.zbid.set(1), transaction({ onPart: "loss" })
  .request(trader.state.coins.subtract(trader.state.zbid)).response(open, stall.state.coins.add(trader.state.zbid))]).precondition(counter);
// A fine that only fits once the units of the refused request are free again.
trader.on("zfine", transaction({ onPart: "loss" }).request(trader.state.coins.subtract(10)).response(stall.state.open.atMost(0), [])
  .error(trader.state.coins.subtract(10))).precondition(counter);
// What cannot be held back, which the build does not see in a callback: it stops the game.
trader.on("zhalt", transaction({ onPart: "loss" }).request(run(() => true), run(({ local }) => { local.zwho = 1; })))
  .precondition(counter);
// A round begins again, also for a trader that holds coins back.
export const round = hub.timelineEvent("round", {});
hub.on("again", round.send({}));
trader.on(round, trader.state.coins.set(0));

export default definePackage({ classes: [hub, stall, trader], root: "partial",
  neighborhood: {
    advertiseEvery: seconds(1), leaveAfter: seconds(4),
    distance: { generic: { touch: -34, near: -42 } },
  },
  adapters: { stall: { generic: "./stall-generic.ts" }, trader: { generic: "./trader-generic.ts" } } });
