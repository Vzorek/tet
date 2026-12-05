import { fileURLToPath } from "node:url";

const authoring = fileURLToPath(new URL("../../native/authoring.js", import.meta.url));

/**
 * The partial golden game (partial-package.test.ts), shared with tests that vary it.
 *
 * Every partial-root runtime construct the build emits: a root class with a rule and an organizer event, LVars, a reaction.
 */
export const partialGoldenSource = `import { definePackage, DeviceClass, object, local, neighborhood, environment, event, observe, setup,
  all, sequence, due } from ${JSON.stringify(authoring)};
const teams = { values: { red: 0, blue: 1 } } as const;
export const referee = new DeviceClass("referee", {
  state: object({
    open: local.number({ min: 0, max: 1 }, 1),
    points: environment.KeyedCounter("team", teams),
    best: environment.Max({ min: 0, max: 300 }),
  }),
}, { singleton: true });
export const won = referee.notification("won", { team: event.u32(0, 1), tally: event.list(2, event.u32(0, 1000)) });
export const bonus = referee.notification("bonus", { team: event.u32(0, 1) });
const claimed = event.capture({ team: event.u32(0, 1) });
export const claim = referee.request("claim", claimed,
  all(referee.state.open.atLeast(1), referee.state.points.at(claimed.team).atLeast(10)),
  sequence(referee.state.open.set(0), won.notify({ team: claimed.team, tally: [7, 300] })));
const award = event.capture({ team: event.u32(0, 1) });
referee.registerEvent("award", award, referee.state.open.atMost(1),
  sequence(referee.state.points.add(award.team, 5), bonus.notify({ team: award.team })));
export const player = new DeviceClass("player", {
  info: object({ team: local.number({ min: 0, max: 1 }, setup.fromBundle("team", teams)) }),
  state: object({
    carrying: neighborhood.number({ min: 0, max: 1 }, 0),
    finished: local.number({ min: 0, max: 1 }, 0),
    cheer: local.number({ min: 0, max: 1 }, 0),
    picks: local.GCounter(),
  }),
});
player.registerEvent("pick", sequence(player.state.carrying.set(1), player.state.picks.add(1)));
const near = event.capture({ lit: observe.neighborhood.sum(player.state.carrying),
  mine: observe.environment(referee.state.points, player.info.team), speed: event.u32(1, 300) });
player.registerEvent("score", near, all(near.lit.atLeast(1), player.state.finished.atMost(0)),
  sequence(referee.state.points.add(player.info.team, 1), referee.state.best.max(near.speed)));
player.registerEvent("claim", referee.state.points.at(player.info.team).atLeast(10), claim.send({ team: player.info.team }));
player.on(won, sequence(player.state.finished.set(1), player.schedule("celebrate", 1000)));
player.registerEvent("celebrate", due(), player.state.cheer.set(1));
export default definePackage({ classes: [referee, player] });
`;
