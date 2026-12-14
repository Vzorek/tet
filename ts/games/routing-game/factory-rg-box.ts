import { defineAdapter } from "../authoring.js";
import type { factory, game } from "./game.js";
import { boxAdapter } from "./router-view.js";
import { factoryView } from "./factory-view.js";

// Device type "rg_box", for a factory on the routing-system box: its touch screen (router-view.ts, docs/screens.md).
defineAdapter<[typeof factory, typeof game], "rg_box">(game => boxAdapter(() => factoryView(game), () => game.events.start(), game));
