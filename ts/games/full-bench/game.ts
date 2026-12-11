import {
  defineGameParams, definePackage, deviceClass, run, runtime, seconds, transaction, Bounded, Sum, number,
} from "../authoring.js";

// The four-board run's game (devices/full_bench_test.py): what a game with a full root in the default mode does, with
// the bench console's two buttons. All share the boss's hit points and a pot; a panel also pays a stall, the other class,
// so that there are two to link. Each board's light button goes to its next event, its tap makes that event.
const game = defineGameParams({
  hit: runtime.number({ min: 1, max: 1000 }, 100),
  hurt: runtime.number({ min: 0, max: 1000 }, 500),
});

// The root's: its tap brings a killed boss back.
export const desk = deviceClass({
  name: "desk",
  singleton: true,
  state: { global: { hp: Bounded({ min: 0, max: 1000 }, 1000), pot: Sum(0) } },
});
const { hp, pot } = desk.state.global;
desk.on("revive", hp.add(1000)).precondition(hp.atMost(0), []);

export const stall = deviceClass({
  name: "stall",
  state: {
    local: {
      coins: number({ min: 0, max: 60_000 }, 0),
      hits: number({ min: 0, max: 60_000 }, 0),
    },
    neighborhood: { open: number({ min: 0, max: 1 }, 1) },
  },
});
stall.on("hit", [hp.subtract(game.params.hit), stall.state.local.hits.add(1)]).precondition(hp.atLeast(1));

export const panel = deviceClass({
  name: "panel",
  state: { local: {
    hits: number({ min: 0, max: 60_000 }, 0),
    spins: number({ min: 0, max: 60_000 }, 0),
    coins: number({ min: 0, max: 60_000 }, 1000),
    refused: number({ min: 0, max: 60_000 }, 0), // payments the stall did not take, or did not answer
    met: number({ min: 0, max: 60_000 }, 0),
    left: number({ min: 0, max: 60_000 }, 0),
  } },
});
panel.on("hit", [hp.subtract(game.params.hit), panel.state.local.hits.add(1)]).precondition(hp.atLeast(1));
// Heals for a badly hurt boss: should it turn out not to have been hurt, the organizer decides about a nursing, which
// then leaves 1, and the game itself undoes a mending.
panel.on("nurse", hp.add(game.params.hit)).precondition(hp.atMost(game.params.hurt), hp.add(1), "manualHighSeverity");
panel.on("mend", hp.add(game.params.hit)).precondition(hp.atMost(game.params.hurt), [], "auto");
// A JS callback.
panel.on("spin", run(({ local, api }) => {
  local.spins += 1;
  api.add.pot(1);
}));
panel.on("pay", transaction({ onPart: "loss" })
  .move(panel.state.local.coins, stall.state.local.coins, 1)
  .error(panel.state.local.refused.add(1)))
  .precondition(stall.far.where(stall.state.neighborhood.open.atLeast(1)));
panel.onEnter(stall.far, panel.state.local.met.add(1));
panel.onLeave(stall.far, panel.state.local.left.add(1));

export default definePackage({
  root: "full",
  classes: [desk, panel, stall],
  neighborhood: { advertiseEvery: seconds(1), leaveAfter: seconds(10) },
  adapters: {
    desk: { "s3-root": "./desk-console.ts" },
    panel: { semaphore: "./panel-console.ts" },
    stall: { semaphore: "./stall-console.ts" },
  },
});
