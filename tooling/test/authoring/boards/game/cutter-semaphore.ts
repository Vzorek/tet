import { defineAdapter, definePoll } from "./authoring.js";
import type { cutter, game } from "./game.js";

// SW1, or `in tap` on the console, cuts; SW2 knocks. A LED for each cut; all blue in a storm.
defineAdapter<[typeof cutter, typeof game], "semaphore">(game => ({
  on: { tap: () => game.events.cut(), sw1_clicked: () => game.events.cut(), sw2_clicked: () => game.events.knock(1) },
  render(_event, api) {
    const cuts = game.state.local.cuts.get(), storm = game.lasting.storm.active();
    for (let i = 0; i < 12; i++) api.leds.set(i, storm ? 0x0000ff : i < cuts % 13 ? 0xff8000 : 0);
    api.text(`pile=${game.state.global.pile.get()} cuts=${cuts} storm=${storm ? 1 : 0}`);
  },
}));

definePoll<typeof cutter>(() => ({ card: false }));
