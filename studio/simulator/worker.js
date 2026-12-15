// The simulated game in its isolated worker (isolated.js). Bundled with game.js by scripts/copy-assets.mjs.
import { SimulatedGame } from "./game.js";
import { simulatedMethods } from "./methods.js";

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
  ...simulatedMethods(() => game),
};

self.onmessage = async ({ data: { id, method, args } }) => {
  try {
    self.postMessage({ id, result: await methods[method](...args) });
  } catch (error) {
    self.postMessage({ id, error: error instanceof Error ? error.message : String(error), ...(error?.place && { place: error.place }) });
  }
};
