// The finished game that the journeys about running and changing a game start with: farmers harvest grain and bring it to a
// mill, a storm comes by the game's schedule and lasts, and the day ends with a pause. The organizer's setup is another file.
export const game = `import { defineGame, definePackage, deviceClass, gameTime, number, runtime, seconds, setup, transaction } from "./authoring.js";

export const game = defineGame({
  params: { crop: runtime.number({ min: 1, max: 20 }, 5), stormLoss: setup.number({ min: 0, max: 20 }) },
});

// A storm stops the harvest while it lasts.
export const storm = game.timelineEvent("storm", {}, { lasts: seconds(300) });

export const mill = deviceClass({
  name: "mill",
  params: { power: setup.number({ min: 1, max: 5 }) },
  state: { local: { flour: number({ min: 0, max: 10000 }, 0) } },
});

export const farmer = deviceClass({
  name: "farmer",
  params: { team: setup.number({ min: 0, max: 1 }, { values: { red: 0, blue: 1 } }) },
  state: { local: { grain: number({ min: 0, max: 100 }, 0), storms: number({ min: 0, max: 100 }, 0) } },
});
const { grain, storms } = farmer.state.local;
farmer.on("harvest", grain.add(game.params.crop)).precondition(storm.inactive());
farmer.on(storm.start, [storms.add(1), grain.subtract(game.params.stormLoss)]);

farmer.onEnter(mill.near, transaction({ onPart: "assumeFailed" })
  .request(grain.atLeast(5), grain.subtract(5))
  .response(mill.state.local.flour.add(mill.params.power)));

export default definePackage({
  root: "full",
  classes: [mill, farmer],
  schedule: [
    { send: storm.send({}), at: gameTime(120), prepared: true },
    { do: "pause", at: gameTime(1800), prepared: true },
  ],
  adapters: {
    game: { generic: "./game-generic.ts" },
    mill: { generic: "./mill-generic.ts" },
    farmer: { generic: "./farmer-generic.ts" },
  },
});
`;

export const setup = `import { createSetup } from "./authoring.js";
import * as rules from "./game.js";

const setup = createSetup(rules, { number: 1, name: "Saturday harvest" });
setup.setParams({ stormLoss: 3 });

// The red team has boxes of its own; the blue team takes what is left.
const farmer = setup.materialize(rules.farmer);
farmer.linkByName("A", { team: "red" });
farmer.linkByName("B", { team: "red" });
farmer.linkManually({ min: 3, max: 4 }, { team: "blue" });

// The painted box is the mill; another may take its place.
const mill = setup.materialize(rules.mill);
mill.linkByMarker({ colour: 1, marking: 4 }, { power: 3 });
mill.linkManually({ min: 1, max: 1 }, { power: 2 });

export default setup;
`;

const farmer = (name, x, more = {}) => ({ name, className: "farmer", player: "farmer", x, y: 45, values: { team: 0 }, ...more });

export const files = {
  "game.ts": game,
  "game-generic.ts": `import { defineAdapter } from "./authoring.js";
import type { game } from "./game.js";

defineAdapter<typeof game>(game => ({
  on: {},
  render: (_event, api) => api.text(game.lasting.storm.active() ? "Storm!" : "Fine weather"),
}));
`,
  "mill-generic.ts": `import { defineAdapter } from "./authoring.js";
import type { mill } from "./game.js";

defineAdapter<typeof mill>(game => ({
  on: {},
  render: (_event, api) => api.text("Flour: " + game.state.local.flour.get()),
}));
`,
  "farmer-generic.ts": `import { defineAdapter } from "./authoring.js";
import type { farmer } from "./game.js";

defineAdapter<typeof farmer>(game => ({
  on: { harvest: () => game.events.harvest() },
  render: (_event, api) => api.text((game.params.team.get() ? "Blue" : "Red") + (game.lasting.storm.active() ? " Storm!" : "") +
    " Grain: " + game.state.local.grain.get() + " Storms: " + game.state.local.storms.get()),
}));
`,
  "players.ts": `import type { Players } from "./schwi.js";

const field = (x: number, y: number) => ({ position: { x, y }, dwellSeconds: { min: 1, max: 3 }, transitions: { mill: 1 } });

export default {
  farmer: {
    objectives: {
      west: field(15, 15),
      east: field(65, 15),
      mill: { position: "Mill", dwellSeconds: { min: 1, max: 3 } },
    },
    speed: { min: 1, max: 2 },
    onObjectiveReached(player, place) {
      if (place !== "mill") player.press("harvest");
    },
  },
} satisfies Players;
`,
  "scenario.json": JSON.stringify({
    seed: 7, duration: 60000, touch: 4, near: 10,
    values: { stormLoss: 3 },
    devices: [
      { name: "Base", className: "game", x: 40, y: 55 },
      { name: "Mill", className: "mill", x: 40, y: 30, values: { power: 2 } },
      farmer("Ann", 20, { identifier: "A" }), farmer("Ben", 30, { identifier: "B" }),
      farmer("Cid", 50, { values: { team: 1 } }), farmer("Dan", 60, { values: { team: 1 } }), farmer("Eva", 70, { values: { team: 1 } }),
    ],
    actions: [{ time: 3000, type: "command", name: "start" }, { time: 4500, type: "input", device: 2, name: "harvest" }],
  }, null, 2),
  "expectations.json": JSON.stringify([{ device: 2, field: "shown", equals: "Red Grain: 5 Storms: 0" }], null, 2),
};
