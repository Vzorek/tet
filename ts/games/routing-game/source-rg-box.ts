import { defineAdapter } from "../authoring.js";
import type { source, game } from "./game.js";
import { boxAdapter } from "./router-view.js";
import { sourceView } from "./source-view.js";

// Device type "rg_box", for a source on the routing-system box: its touch screen (router-view.ts, docs/screens.md).
defineAdapter<[typeof source, typeof game], "rg_box">(game => boxAdapter(() => sourceView(game), () => game.events.start(), game));
