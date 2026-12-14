import { defineAdapter } from "../authoring.js";
import type { trader } from "./game.js";

// Device type "generic": a button per event.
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
    zzkeep: () => game.events.zzkeep(),
    zzkept: () => game.events.zzkept(),
  },
  // What did not come about is the screen's alone: a failed trade changes no state.
  context: { failures: 0, last: "" },
  render(event, api, ctx) {
    if (event.kind === "tradeFailed") {
      ctx.failures += 1;
      ctx.last = `${event.trade} ${event.failure}`;
    }
    api.text(`coins=${game.state.local.coins.get()} gold=${game.state.local.gold.get()} goods=${game.state.local.goods.get()} ` +
      `gems=${game.state.local.gems.get()} failed=${ctx.failures}${ctx.last ? ` (${ctx.last})` : ""}`);
  },
}));
