import { defineAdapter, definePoll } from "./authoring.js";
import type { cutter, game } from "./game.js";

// The middle of the right cross cuts, each other button knocks with its number. The 10×10 fills with the cuts, the strip on top is green while one may cut; all blue in a storm.
defineAdapter<[typeof cutter, typeof game], "logic">(game => ({
  context: { cuts: 0 },
  on: {
    right_enter_clicked: () => game.events.cut(),
    left_up_clicked: () => game.events.knock(1),
    left_down_clicked: () => game.events.knock(2),
    left_left_clicked: () => game.events.knock(3),
    left_right_clicked: () => game.events.knock(4),
    left_enter_clicked: () => game.events.knock(5),
    right_up_clicked: () => game.events.knock(6),
    right_down_clicked: () => game.events.knock(7),
    right_left_clicked: () => game.events.knock(8),
    right_right_clicked: () => game.events.knock(9),
  },
  render(_event, api, ctx) {
    const cuts = game.state.local.cuts.get(), storm = game.lasting.storm.active();
    for (let i = 0; i < 100; i++) api.display.set(i % 10, Math.floor(i / 10), storm ? 0x0000ff : i < cuts ? 0xff8000 : 0);
    api.status.fill(storm ? 0x0000ff : game.state.local.tired.get() ? 0xff0000 : 0x00ff00);
    if (cuts > ctx.cuts) api.playSound("beep");
    ctx.cuts = cuts;
    api.text(`pile=${game.state.global.pile.get()} cuts=${cuts} storm=${storm ? 1 : 0}`);
  },
}));

definePoll<typeof cutter>(() => ({ card: false }));
