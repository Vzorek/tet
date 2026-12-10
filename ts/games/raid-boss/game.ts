import { defineGameInfo, definePackage, DeviceClass, global, local, object, setup } from "../authoring.js";

// A raid boss: one boss's hit points, shown on every altar. One team hits it at altars, the other heals it at shrines,
// and neither can take them past 0 or 1000, so a heal of an unhurt boss is wasted (tet/docs/shared-state.md).

/** What one hit and one heal do, in hit points. */
const game = defineGameInfo(object({
  hit: local.number({ min: 1, max: 1000 }, setup.fromBundle("hit")),
  heal: local.number({ min: 1, max: 1000 }, setup.fromBundle("heal")),
}));

export const boss = new DeviceClass("boss", {
  state: object({ hp: global.Bounded({ min: 0, max: 1000 }, 1000) }),
}, { singleton: true });
/** The organizer's: a boss that was killed stands up whole. */
boss.registerEvent("revive", boss.state.hp.atMost(0), boss.state.hp.add(1000));

export const altar = new DeviceClass("altar", { state: object({ hits: local.number({ min: 0, max: 60_000 }, 0) }) });
altar.registerEvent("hit", boss.state.hp.atLeast(1), [boss.state.hp.subtract(game.info.hit), altar.state.hits.add(1)]);

export const shrine = new DeviceClass("shrine", { state: object({ heals: local.number({ min: 0, max: 60_000 }, 0) }) });
shrine.registerEvent("heal", [boss.state.hp.add(game.info.heal), shrine.state.heals.add(1)]);

export default definePackage({
  root: "full",
  classes: [boss, altar, shrine],
  adapters: {
    boss: { generic: "./boss-generic.ts" },
    altar: { generic: "./altar-generic.ts" },
    shrine: { generic: "./shrine-generic.ts" },
  },
});
