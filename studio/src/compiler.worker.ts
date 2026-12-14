import {
  initializeBrowserCompiler,
  buildBrowserGame,
} from "../../ts/analysis/browser-game";
import { compilePlayers } from "./check-players";
import authoring from "../../ts/games/authoring.d.ts?raw";
import model from "../../ts/verification/model.ts?raw";
const raw = import.meta.glob("../node_modules/typescript/lib/lib.*.d.ts", {
  query: "?raw",
  import: "default",
  eager: true,
});
const libraries = Object.fromEntries(
  Object.entries(raw).map(([path, text]) => [
    "/lib/" + path.split("/").pop(),
    text as string,
  ]),
);
let ready: Promise<void> | undefined;
// The devices' engine, which loads each class as a device would.
let engine: Promise<any> | undefined;
self.onmessage = async ({ data: { id, method, args } }) => {
  try {
    if (method === "players") {
      self.postMessage({ id, result: compilePlayers(args[0], libraries, args[1]) });
      return;
    }
    if (method !== "build") throw new Error("Unknown compiler request");
    // This worker runs the project's code, so it can load nothing itself (simulator/isolated.js).
    const assets = args[1];
    ready ??= initializeBrowserCompiler(assets);
    await ready;
    const files = {
      ...args[0],
      "/authoring.d.ts": authoring,
      "/verification/model.ts": model,
    };
    const config = JSON.parse(
      args[0]["game.build.json"] ?? '{"name":"studio-game","revision":1}',
    );
    if (
      typeof config.name !== "string" ||
      !/^[-a-zA-Z0-9_]{1,64}$/.test(config.name) ||
      !Number.isInteger(config.revision) ||
      config.revision < 1 ||
      config.revision > 0xffffffff
    )
      throw new Error(
        "game.build.json needs a name (letters, numbers, - or _) and a revision from 1 to 4294967295",
      );
    engine ??= import(
      /* @vite-ignore */ URL.createObjectURL(
        new Blob([assets.engine], { type: "text/javascript" }),
      )
    ).then((module) => 
      module.default({
        locateFile: (name: string) => name,
        instantiateWasm: (imports: WebAssembly.Imports, done: Function) =>
          WebAssembly.instantiate(
            assets.engineWasm as ArrayBuffer,
            imports,
          ).then((it) => done(it.instance, it.module)),
      }),
    );
    const loader = await engine;
    const result = await buildBrowserGame(files, {
      libraries,
      loadLogic: (classes, arenaBytes, deviceType) =>
        loader.loadLogic(classes, arenaBytes, deviceType ?? ""),
      name: config.name,
      revision: config.revision,
    });
    self.postMessage({ id, result });
  } catch (error) {
    ready = undefined;
    engine = undefined;
    self.postMessage({
      id,
      error: error instanceof Error ? error.message : String(error),
    });
  }
};
