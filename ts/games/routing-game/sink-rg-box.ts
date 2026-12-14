import { defineAdapter } from "../authoring.js";
import type { sink, game } from "./game.js";
import { boxAdapter } from "./router-view.js";
import { sinkView } from "./sink-view.js";

// Device type "rg_box", for a sink on the routing-system box: its touch screen (router-view.ts, docs/screens.md).
defineAdapter<[typeof sink, typeof game], "rg_box">(game => boxAdapter(() => sinkView(game), () => game.events.start(), game));
