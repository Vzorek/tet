import { defineAdapter } from "../authoring.js";
import type { sink } from "./game.js";
import { boxAdapter } from "./router-view.js";
import { sinkView } from "./sink-view.js";

// Device type "rg_box", for a sink on the routing-system box: its touch screen (router-view.ts, tet/docs/rg-box.md).
defineAdapter<typeof sink>(game => boxAdapter(() => sinkView(game), () => game.events.start(), () => game.time.get()));
