import { defineAdapter } from "../authoring.js";
import type { factory } from "./game.js";
import { boxAdapter } from "./router-view.js";
import { factoryView } from "./factory-view.js";

// Device type "rg_box", for a factory on the routing-system box: its touch screen (router-view.ts, tet/docs/rg-box.md).
defineAdapter<typeof factory>(game => boxAdapter(() => factoryView(game), () => game.events.start(), () => game.time.get()));
