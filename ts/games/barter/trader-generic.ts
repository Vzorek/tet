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
    zfine: () => game.events.zfine(),
    zhalt: () => game.events.zhalt(),
  },
  render() {
    return `coins=${game.state.coins.get()} gold=${game.state.gold.get()} goods=${game.state.goods.get()} ` +
      `gems=${game.state.gems.get()}`;
  },
}));
