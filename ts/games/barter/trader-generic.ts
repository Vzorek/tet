import { defineAdapter } from "../authoring.js";
import type { trader } from "./game.js";

// Device type "generic": a button per event.
let failures = 0;
let last = "";
defineAdapter<typeof trader>(game => ({
  on: {
    earn: () => game.events.earn(),
    spend: () => game.events.spend(),
    leak: () => game.events.leak(),
    seal: () => game.events.seal(),
    tap: () => game.events.tap(),
    untap: () => game.events.untap(),
    swap: () => game.events.swap(),
    sell: () => game.events.sell(),
    tip: () => game.events.tip(),
    vend: () => game.events.vend(),
    ward: () => game.events.ward(),
    zap: () => game.events.zap(),
    pay: () => game.events.pay(),
    clip: () => game.events.clip(),
    coax: () => game.events.coax(),
    mix: () => game.events.mix(),
    zbid: () => game.events.zbid(),
    zhalt: () => game.events.zhalt(),
    zquote: () => game.events.zquote(),
    zstock: () => game.events.zstock(),
  },
  render(_paused, _now, reason, _guestType, _guestId, _guestRefused, tradeType, tradeFailure) {
    // What did not come about is the screen's alone: a failed trade changes no state.
    if (reason === "tradeFailed") {
      failures += 1;
      last = `${tradeType} ${tradeFailure}`;
    }
    return `coins=${game.state.coins.get()} gold=${game.state.gold.get()} goods=${game.state.goods.get()} ` +
      `gems=${game.state.gems.get()} failed=${failures}${last ? ` (${last})` : ""}`;
  },
}));
