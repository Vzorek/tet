import {
  definePackage, deviceClass, all, seconds, run, transaction, device, number, Sum, Flag, ring, defineGame, event,
} from "../authoring.js";

// A test game for transactions whose giving fields the holders' own rules also change
// (docs/rules.md), used by partial_transaction_tests. A trader swaps 2
// coins for 1 of a stall's goods (`swap`, assumeSucceeded) and sells 2 gold for 1 of its gems (`sell`, assumeFailed): a transfer both
// ways in both modes, a write in each half. Each side's own events add to and take from the fields it gives, counting what they did, so a test
// can count every unit; the trader's `drip` tick takes coins with a clamp while it leaks, its `pour` tick adds goods with
// a clamp while tapped. A `tip` (assumeFailed) gives as many coins as the trader's field says, which the offer carries.
// `zquote` and `zstock` carry messages: the stall's answer names its price, which the trader pays when the accept comes,
// or says whether it has stock, and the trader's offer passes its wealth on.
export const game = defineGame({ state: { global: { trades: Sum() } } });

export const stall = deviceClass({
  name: "stall",
  state: {
    local: {
      coins: number({ min: 0, max: 1000 }, 0),
      gold: number({ min: 0, max: 1000 }, 0),
      goods: number({ min: 0, max: 20 }, 10),
      gems: number({ min: 0, max: 20 }, 10),
      made: number({ min: 0, max: 1_000_000 }, 0),
      used: number({ min: 0, max: 1_000_000 }, 0),
      zprice: number({ min: 1, max: 9 }, 4),
      zstock: number({ min: 0, max: 5 }, 1),
      zzbuyer: device(),
      zzlog: ring(4, { min: 0, max: 9 }),
      zzrang: number({ min: 0, max: 9 }, 0),
      zzseen: number({ min: 0, max: 9 }, 0),
      zzsold: Flag(),
      zzshut: Flag(),
    },
    neighborhood: { open: number({ min: 0, max: 1 }, 1) },
  },
});
stall.on("make", [stall.state.local.goods.add(1), stall.state.local.gems.add(1), stall.state.local.made.add(1)])
  .precondition(all(stall.state.local.goods.atMost(19), stall.state.local.gems.atMost(19)));
stall.on("use", [stall.state.local.goods.subtract(1), stall.state.local.gems.subtract(1), stall.state.local.used.add(1)])
  .precondition(all(stall.state.local.goods.atLeast(1), stall.state.local.gems.atLeast(1)));
stall.on("zdear", stall.state.local.zprice.set(9));

export const trader = deviceClass({
  name: "trader",
  state: {
    local: {
      coins: number({ min: 0, max: 20 }, 10),
      gold: number({ min: 0, max: 20 }, 10),
      goods: number({ min: 0, max: 1000 }, 0),
      gems: number({ min: 0, max: 1000 }, 0),
      earned: number({ min: 0, max: 1_000_000 }, 0),
      spent: number({ min: 0, max: 1_000_000 }, 0),
      leaking: number({ min: 0, max: 1 }, 0),
      tapped: number({ min: 0, max: 1 }, 0),
      tip: number({ min: 1, max: 5 }, 3),
      zbid: number({ min: 1, max: 9 }, 3),
      zwho: device(),
      zzkey: number({ min: 0, max: 2 }, 0),
    },
    neighborhood: { wealth: number({ min: 0, max: 20 }, 10) },
  },
});
trader.on("earn", [trader.state.local.coins.add(1), trader.state.local.gold.add(1), trader.state.local.earned.add(1)])
  .precondition(all(trader.state.local.coins.atMost(19), trader.state.local.gold.atMost(19)));
trader.on("spend", [trader.state.local.coins.subtract(1), trader.state.local.gold.subtract(1), trader.state.local.spent.add(1)])
  .precondition(all(trader.state.local.coins.atLeast(1), trader.state.local.gold.atLeast(1)));
trader.on("leak", trader.state.local.leaking.set(1)).precondition(trader.state.local.leaking.atMost(0));
trader.on("seal", trader.state.local.leaking.set(0)).precondition(trader.state.local.leaking.atLeast(1));
trader.every(seconds(1), trader.state.local.coins.subtractClamped(3)).precondition(trader.state.local.leaking.atLeast(1));
trader.on("tap", trader.state.local.tapped.set(1)).precondition(trader.state.local.tapped.atMost(0));
trader.on("untap", trader.state.local.tapped.set(0)).precondition(trader.state.local.tapped.atLeast(1));
trader.every(seconds(1), trader.state.local.goods.addClamped(300)).precondition(trader.state.local.tapped.atLeast(1));

const counter = stall.near.where(stall.state.neighborhood.open.atLeast(1));
const open = stall.state.neighborhood.open.atLeast(1);
trader.on("swap", transaction({ onPart: "assumeSucceeded" })
  .request([trader.state.local.coins.subtract(2), trader.state.local.goods.add(1)])
  .response(open, [stall.state.local.coins.add(2), stall.state.local.goods.subtract(1)]))
  .precondition(all(counter, trader.state.local.coins.atLeast(2)));
trader.on("sell", transaction({ onPart: "assumeFailed" })
  .request([trader.state.local.gold.subtract(2), trader.state.local.gems.add(1)])
  .response(open, [stall.state.local.gold.add(2), stall.state.local.gems.subtract(1)]))
  .precondition(all(counter, trader.state.local.gold.atLeast(2)));
const tip = transaction({ onPart: "assumeFailed", offer: { tip: trader.state.local.tip } });
trader.on("tip", tip
  .request(trader.state.local.coins.subtract(trader.state.local.tip))
  .response(open, stall.state.local.coins.add(tip.offer.tip)))
  .precondition(all(counter, trader.state.local.coins.atLeast(3)));

// The same trade as `swap` in two halves, each side changing its own fields alone, in both modes; the trader's screen
// counts what did not come about.
const halves = (onPart: "assumeFailed" | "assumeSucceeded") => transaction({ onPart })
  .request(trader.state.local.coins.atLeast(2), [trader.state.local.coins.subtract(2), trader.state.local.goods.add(1)])
  .response(open, [stall.state.local.coins.add(2), stall.state.local.goods.subtract(1)]);
trader.on("vend", halves("assumeFailed")).precondition(counter);
trader.on("ward", halves("assumeSucceeded")).precondition(counter);
// A request that is a callback: 15 coins once the stall agrees, refused at once when they do not fit.
trader.on("zap", transaction({ onPart: "assumeFailed" }).request(run(() => true), run(({ local }) => { local.coins += 15; })))
  .precondition(counter);
// Every way to pay, each held back whole until the stall agrees: an advertised number, a clamped change, a callback.
const paid = stall.state.local.made.add(5);
trader.on("pay", transaction({ onPart: "assumeFailed" }).request(trader.state.neighborhood.wealth.subtract(5)).response(open, paid)).precondition(counter);
trader.on("clip", transaction({ onPart: "assumeFailed" })
  .request([trader.state.local.coins.subtractClamped(5), trader.state.local.goods.add(1)]).response(open, paid)).precondition(counter);
trader.on("coax", transaction({ onPart: "assumeFailed" })
  .request(run(() => true), run(({ local }) => { if (local.coins >= 5) local.coins -= 5; })).response(open, paid)).precondition(counter);
// Gems from the stall beside goods: its half too is held back until the trader confirms.
trader.on("mix", transaction({ onPart: "assumeFailed" })
  .request([trader.state.local.goods.add(5), trader.state.local.gems.add(1)])
  .response(open, [stall.state.local.goods.subtract(5), stall.state.local.gems.subtract(1)])).precondition(counter);
// A value the response reads in the offer, which another step of the rule changes: both halves read what it left.
const bid = transaction({ onPart: "assumeFailed", offer: { bid: trader.state.local.zbid } });
trader.on("zbid", [trader.state.local.zbid.set(1), bid
  .request(trader.state.local.coins.subtract(trader.state.local.zbid)).response(open, stall.state.local.coins.add(bid.offer.bid))]).precondition(counter);
// What cannot be held back, which the build does not see in a callback: it stops the game.
trader.on("zhalt", transaction({ onPart: "assumeFailed" }).request(run(() => true), run(({ local }) => { local.zwho = 1; })))
  .precondition(counter);
// The stall's price comes in its answer, a local field passed on: the trader pays it when the accept comes, and declines
// when it no longer has the coins; the stall takes its own price, which its answer said.
const quote = transaction({ onPart: "assumeFailed", answer: { price: stall.state.local.zprice } });
trader.on("zquote", quote.request(trader.state.local.coins.subtract(quote.answer.price))
  .response(open, stall.state.local.coins.add(stall.state.local.zprice)))
  .precondition(counter);
// Whether the stall has stock comes as a test in its answer, the trader's wealth in its offer: the trader declines when
// it has none (the stall's clamped take lets it accept even then, so that the trader's test decides), the stall
// refuses a poor trader.
const stock = transaction({ onPart: "assumeFailed", offer: { wealth: trader.state.neighborhood.wealth },
  answer: { inStock: event.flag(stall.state.local.zstock.atLeast(1)) } });
trader.on("zstock", stock.request(stock.answer.inStock.atLeast(1), trader.state.local.goods.add(1))
  .response(stock.offer.wealth.atLeast(5), stall.state.local.zstock.subtractClamped(1))).precondition(counter);
// A held response that writes what is not an amount (docs/rules.md#transactions): the buyer's id, a Flag the stall
// raises as it sells, a log entry and a timer, all held back until the trader confirms. `zzkeep` sells the one key: its
// response tests the Flag, so a second buyer is refused while the first is held; `zzkept` does not test it, so that
// several traders' parts may hold the same writes at once, but its answer says whether the stall is shut, a Flag only
// `zzkeep` raises, so a `zzkept` while a `zzkeep` is held is refused. The trader declines at the accept when it has fewer
// coins than the stall's price, so that a test can end the part unmade.
const bell = stall.timer("zzbell");
stall.on(bell, stall.state.local.zzrang.add(1));
const sales = [stall.state.local.zzbuyer.set(trader.id), stall.state.local.zzsold.raise(),
  stall.state.local.zzlog.append(7), bell.start(seconds(2))];
const keep = transaction({ onPart: "assumeFailed", answer: { price: stall.state.local.zprice } });
trader.on("zzkeep", keep.request(trader.state.local.coins.atLeast(keep.answer.price), trader.state.local.zzkey.add(1))
  .response(stall.state.local.zzsold.atMost(0), [stall.state.local.zzbuyer.set(trader.id), stall.state.local.zzsold.raise(),
    stall.state.local.zzlog.append(7), bell.start(seconds(2)), stall.state.local.zzshut.raise()])).precondition(counter);
const kept = transaction({ onPart: "assumeSucceeded",
  answer: { price: stall.state.local.zprice, shut: event.flag(stall.state.local.zzshut.atLeast(1)) } });
trader.on("zzkept", kept.request(trader.state.local.coins.atLeast(kept.answer.price), trader.state.local.zzkey.add(1))
  .response(open, sales)).precondition(counter);
// The stall's own rules that test what a held response writes.
stall.on("zzlook", stall.state.local.zzseen.add(1)).precondition(stall.state.local.zzbuyer.absent());
stall.on("zzfill", stall.state.local.zzseen.add(1)).precondition(stall.state.local.zzsold.atMost(0));
// A round begins again, also for a trader that holds coins back.
export const round = game.timelineEvent("round", {});
game.on("again", round.send({}));
trader.on(round, trader.state.local.coins.set(0));

export default definePackage({ classes: [stall, trader], root: "partial",
  neighborhood: {
    advertiseEvery: seconds(1), leaveAfter: seconds(4),
    distance: { generic: { touch: -34, near: -42 } },
  },
  adapters: { stall: { generic: "./stall-generic.ts" }, trader: { generic: "./trader-generic.ts" } } });
