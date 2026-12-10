import { fileURLToPath } from "node:url";

const authoring = fileURLToPath(new URL("../../games/authoring.js", import.meta.url));

/**
 * The partial golden game (partial-package.test.ts), shared with tests that vary it.
 *
 * Every partial-root runtime construct the build emits: a root class with a rule and an organizer event, LVars, a reaction.
 */
export const partialGoldenSource = `import { definePackage, deviceClass, local, neighborhood, environment, event, observe, setup,
  all, sequence } from ${JSON.stringify(authoring)};
const teams = { values: { red: 0, blue: 1 } } as const;
export const referee = deviceClass({
  name: "referee", singleton: true,
  state: {
    open: local.number({ min: 0, max: 1 }, 1),
    points: environment.KeyedCounter("team", teams),
    best: environment.Max({ min: 0, max: 300 }),
  },
});
export const won = referee.timelineEvent("won", { team: event.u32(0, 1), tally: event.list(2, event.u32(0, 1000)) });
export const bonus = referee.timelineEvent("bonus", { team: event.u32(0, 1) });
export const claim = referee.request("claim", { team: event.u32(0, 1) });
referee.on(claim, sequence(referee.state.open.set(0), won.send({ team: claim.data.team, tally: [7, 300] })))
  .precondition(all(referee.state.open.atLeast(1), referee.state.points.at(claim.data.team).atLeast(10)));
const award = referee.input("award", { team: event.u32(0, 1) });
referee.on(award, sequence(referee.state.points.add(award.team, 5), bonus.send({ team: award.team })))
  .precondition(referee.state.open.atMost(1));
export const player = deviceClass({
  name: "player",
  params: { team: setup.number({ min: 0, max: 1 }, teams) },
  state: {
    carrying: neighborhood.number({ min: 0, max: 1 }, 0),
    finished: local.number({ min: 0, max: 1 }, 0),
    cheer: local.number({ min: 0, max: 1 }, 0),
    picks: local.GCounter(),
  },
});
player.on("pick", sequence(player.state.carrying.set(1), player.state.picks.add(1)));
const near = player.input("score", { lit: player.far.sum(player.state.carrying),
  mine: observe.environment(referee.state.points, player.params.team), speed: event.u32(1, 300) });
player.on(near, sequence(referee.state.points.add(player.params.team, 1), referee.state.best.max(near.speed)))
  .precondition(all(near.lit.atLeast(1), player.state.finished.atMost(0)));
player.on("claim", claim.send({ team: player.params.team }))
  .precondition(referee.state.points.at(player.params.team).atLeast(10));
const celebrate = player.timer("celebrate");
player.on(won, sequence(player.state.finished.set(1), celebrate.start(1000)));
player.on(celebrate, player.state.cheer.set(1));
export default definePackage({ classes: [referee, player] });
`;
