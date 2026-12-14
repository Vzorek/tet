import { defineAdapter } from "../authoring.js";
import type { sink, game } from "./game.js";
import { lineAdapter } from "./router-view.js";
import { sinkView } from "./sink-view.js";

// Device type "generic", for a sink: the event `tick` in, one text line out (router-view.ts).
defineAdapter<[typeof sink, typeof game]>(game => lineAdapter(() => sinkView(game), () => game.events.start(), game));
