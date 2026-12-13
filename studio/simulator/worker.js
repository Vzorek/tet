// The simulated game in its isolated worker (isolated.js). Bundled with game.js by scripts/copy-assets.mjs.
import { SimulatedGame } from "./game.js";

let game;

const load = script => import(URL.createObjectURL(new Blob([script], { type: "text/javascript" })));

const methods = {
  async load({ engine, wasm }, payload) {
    const module = await (await load(engine)).default({
      locateFile: name => name,
      instantiateWasm: (imports, done) => WebAssembly.instantiate(wasm, imports).then(it => done(it.instance, it.module)),
    });
    const players = payload.players ? (await load(payload.players + "\n//# sourceURL=players.js")).default : {};
    game?.dispose();
    game = new SimulatedGame(module, { ...payload, players });
    game.prepare();
    game.start();
    return game.view();
  },
  /// Lets time pass, unless it stands.
  play(seconds) {
    if (!game.frozen)
      game.play(seconds);

    return game.view();
  },
  /// What the next game of the project takes up again (docs/app.md).
  keep: () => game.keep(),
  /// A second, while time stands.
  step() {
    game.play(1);
    return game.view();
  },
  execute: command => game.execute(command),
  ask: form => game.ask(form),
  takeOver(i, taken) { game.takeOver(i, taken); return game.view(); },
  move(i, x, y) {
    const { width = 80, height = 60 } = game.scenario.field ?? {};
    game.move(i, x * width, y * height);
    return game.view();
  },
  hold(i, button, on) { game.hold(i, button, on); },
  press(i, button) { return game.press(i, button); },
  /// Player `i`, taken over, holds card `card` to `station`, by default the one they touch, for `input`, or takes it away again.
  present(i, card, station, input) {
    const presented = game.present(i, game.frame.cards[card].name, station, input);
    return { ...game.view(), presented };
  },
  withdraw(card) { game.withdraw(card); return game.view(); },
  power(i, on) { game.power(i, on); return game.view(); },
  log: (since, limit, trace) => game.log(since, limit, trace),
};

self.onmessage = async ({ data: { id, method, args } }) => {
  try {
    self.postMessage({ id, result: await methods[method](...args) });
  } catch (error) {
    self.postMessage({ id, error: error instanceof Error ? error.message : String(error) });
  }
};
