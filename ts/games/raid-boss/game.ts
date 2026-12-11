import { definePackage, defineGameParams, deviceClass, runtime, setup, Bounded, number } from "../authoring.js";

// A raid boss: one boss's hit points, shown on every altar. One team hits it at altars, the other heals it at shrines,
// and neither can take them past 0 or 1000, so a heal of an unhurt boss is wasted (docs/state.md).

/**
 * What one hit and one heal do, in hit points; how many a badly hurt boss has at most, and what is left of a nursing that was
 * not called for. The organizer may change all but the heals during the game.
 */
const game = defineGameParams({
  hit: runtime.number({ min: 1, max: 1000 }, 100),
  heal: setup.number({ min: 1, max: 1000 }),
  hurt: runtime.number({ min: 0, max: 1000 }, 500),
  drop: runtime.number({ min: 0, max: 1000 }, 1),
});

export const boss = deviceClass({ name: "boss", singleton: true, state: { global: { hp: Bounded({ min: 0, max: 1000 }, 1000) } } });
/**
 * The organizer's: a boss that was killed stands up whole. One that turns out to have lived
 * need not.
 */
boss.on("revive", boss.state.global.hp.add(1000)).precondition(boss.state.global.hp.atMost(0), []);

export const altar = deviceClass({ name: "altar", state: { local: { hits: number({ min: 0, max: 60_000 }, 0) } } });
altar.on("hit", [boss.state.global.hp.subtract(game.params.hit), altar.state.local.hits.add(1)]).precondition(boss.state.global.hp.atLeast(1));
// A careful hit, which is to leave the boss alive: it does not happen if it would kill it, and is taken back if it did.
altar.on("spare", boss.state.global.hp.subtract(game.params.hit)).postcondition(boss.state.global.hp.atLeast(1), [], "auto");
export const shrine = deviceClass({ name: "shrine", state: { local: { heals: number({ min: 0, max: 60_000 }, 0) } } });
shrine.on("heal", [boss.state.global.hp.add(game.params.heal), shrine.state.local.heals.add(1)]);
// Heals for a boss that is badly hurt. If it turns out that it was not, the game takes back a mending, and the organizer may
// leave a drop of a nursing.
shrine.on("mend", boss.state.global.hp.add(game.params.heal)).precondition(boss.state.global.hp.atMost(game.params.hurt), [], "auto");
shrine.on("nurse", boss.state.global.hp.add(game.params.heal)).precondition(boss.state.global.hp.atMost(game.params.hurt), boss.state.global.hp.add(game.params.drop), "manualLowSeverity");

export default definePackage({
  root: "full",
  classes: [boss, altar, shrine],
  adapters: {
    boss: { generic: "./boss-generic.ts" },
    altar: { generic: "./altar-generic.ts" },
    shrine: { generic: "./shrine-generic.ts" },
  },
});
