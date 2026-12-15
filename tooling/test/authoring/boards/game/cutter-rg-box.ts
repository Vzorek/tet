import { defineAdapter, definePoll } from "./authoring.js";
import type { cutter, game } from "./game.js";

// The left button on the screen cuts, the others knock; the screen tells the pile, the storm and whether a card lay on the reader.
defineAdapter<[typeof cutter, typeof game], "rg_box">(game => ({
  context: { cuts: 0 },
  on: { primary: () => game.events.cut(), secondary: () => game.events.knock(1), back: () => game.events.knock(2) },
  render(_event, api, ctx) {
    const cuts = game.state.local.cuts.get(), storm = game.lasting.storm.active();
    api.screen.title(storm ? "Storm" : "Wood");
    api.screen.body(`Pile: ${game.state.global.pile.get()}\nCut here: ${cuts}${game.state.local.cards.get() ? "\nA card was here" : ""}`);
    api.screen.button("primary", "Cut", !storm && !game.paused.get() && !game.state.local.tired.get());
    api.screen.button("secondary", "Knock");
    api.screen.button("back", "Knock 2");
    if (cuts > ctx.cuts) api.playSound("beep");
    ctx.cuts = cuts;
  },
}));

definePoll<typeof cutter>((_now, hardware) => ({ card: hardware.read("card") > 0 }));
