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
    if (game.running)
      game.play(seconds);

    return game.view();
  },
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
  /// Player `i`, taken over, holds card `card` to the station they touch, or takes it away again.
  present(i, card) { game.present(i, game.frame.cards[card].name); return game.view(); },
  withdraw(card) { game.withdraw(card); return game.view(); },
};

self.onmessage = async ({ data: { id, method, args } }) => {
  try {
    self.postMessage({ id, result: await methods[method](...args) });
  } catch (error) {
    self.postMessage({ id, error: error instanceof Error ? error.message : String(error) });
  }
};
