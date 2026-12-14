import { defineAdapter } from "../authoring.js";
import type { source, game } from "./game.js";
import { lineAdapter } from "./router-view.js";
import { sourceView } from "./source-view.js";

// Device type "generic", for a source: the event `tick` in, one text line out (router-view.ts).
defineAdapter<[typeof source, typeof game]>(game => lineAdapter(() => sourceView(game), () => game.events.start(), game));
