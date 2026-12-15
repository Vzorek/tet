import { defineAdapter, definePoll } from "./authoring.js";
import type { cutter, game } from "./game.js";

// The D-pad's up cuts, its other buttons and BOOT knock. A block of wood for each cut, the bar on top green while one may cut; all blue in a storm.
defineAdapter<[typeof cutter, typeof game], "robodeck">(game => ({
  on: {
    up_clicked: () => game.events.cut(),
    down_clicked: () => game.events.knock(1),
    left_clicked: () => game.events.knock(2),
    right_clicked: () => game.events.knock(3),
    boot: () => game.events.knock(4),
  },
  render(_event, api) {
    const cuts = game.state.local.cuts.get(), storm = game.lasting.storm.active();
    api.panel.fill(storm ? 0x0000ff : 0);
    if (!storm) {
      api.panel.rect(0, 0, 64, 6, game.state.local.tired.get() ? 0xff0000 : 0x00ff00);
      for (let i = 0; i < cuts % 43; i++) api.panel.rect(i % 6 * 10 + 3, Math.floor(i / 6) * 8 + 8, 8, 6, 0xff8000);
    }
    api.text(`pile=${game.state.global.pile.get()} cuts=${cuts} storm=${storm ? 1 : 0}`);
  },
}));

definePoll<typeof cutter>(() => ({ card: false }));
