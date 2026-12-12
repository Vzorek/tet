import { definePackage, defineGame, deviceClass, event, number, Sum } from "../authoring.js";

// A game with a full root whose players' chords carry their buttons (docs/screens.md): a device adapter passes a
// chord's `buttons`, a parameter of its hardware event, into the input of the event `chord`, which records it; `strum`
// is a chord whose buttons no handler passes on, and records nothing of them. Each counts in the game's `plays`.
export const game = defineGame({
  state: { global: { plays: Sum() } },
});

export const player = deviceClass({
  name: "player",
  state: { local: {
    buttons: number({ min: 0, max: 31 }, 0),
    chords: number({ min: 0, max: 1000 }, 0),
    strums: number({ min: 0, max: 1000 }, 0),
  } },
});

export const chord = player.input("chord", { buttons: event.u32(0, 31) });
player.on(chord, [player.state.local.buttons.set(chord.buttons), player.state.local.chords.add(1), game.state.global.plays.add(1)])
  .precondition(player.state.local.chords.atMost(999));
player.on("strum", [player.state.local.strums.add(1), game.state.global.plays.add(1)]).precondition(player.state.local.strums.atMost(999));

export default definePackage({ classes: [player], root: "full",
  adapters: { player: { generic: "./player-generic.ts", logic: "./player-logic.ts" }, game: { generic: "./game-generic.ts" } } });
