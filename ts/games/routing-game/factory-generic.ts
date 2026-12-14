import { defineAdapter } from "../authoring.js";
import type { factory, game } from "./game.js";
import { lineAdapter } from "./router-view.js";
import { factoryView } from "./factory-view.js";

// Device type "generic", for a factory: the event `tick` in, one text line out (router-view.ts).
defineAdapter<[typeof factory, typeof game]>(game => lineAdapter(() => factoryView(game), () => game.events.start(), game));
