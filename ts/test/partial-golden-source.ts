import { fileURLToPath } from "node:url";

const authoring = fileURLToPath(new URL("../../games/authoring.js", import.meta.url));

/**
 * The partial golden game (partial-package.test.ts), shared with tests that vary it.
 *
 * Every partial-root runtime construct the build emits: a root class with a rule and an organizer event, LVars, a reaction.
 */
export const partialGoldenSource = `import { definePackage, defineGame, deviceClass, event, observe, setup, all, sequence, Sum, keyed, Max, number } from ${JSON.stringify(authoring)};
const teamNames = ["red", "blue"] as const;
export const game = defineGame({ state: {
    local: { open: number({ min: 0, max: 1 }, 1) },
    global: {
      teams: keyed({ points: Sum() }, teamNames),
      best: Max({ min: 0, max: 300 }),
    },
  },
});
export const won = game.timelineEvent("won", { team: event.u32(0, 1), tally: event.list(2, event.u32(0, 1000)) });
export const bonus = game.timelineEvent("bonus", { team: event.key(teamNames) });
export const claim = game.request("claim", { team: event.key(teamNames) });
game.on(claim, sequence(game.state.local.open.set(0), won.send({ team: claim.data.team, tally: [7, 300] })))
  .precondition(all(game.state.local.open.atLeast(1), game.state.global.teams.get(claim.data.team).points.atLeast(10)));
const award = game.input("award", { team: event.key(teamNames) });
game.on(award, sequence(game.state.global.teams.get(award.team).points.add(5), bonus.send({ team: award.team })))
  .precondition(game.state.local.open.atMost(1));
export const player = deviceClass({
  name: "player",
  params: { team: setup.key(teamNames) },
  state: {
    local: {
      finished: number({ min: 0, max: 1 }, 0),
      cheer: number({ min: 0, max: 1 }, 0),
      picks: Sum(),
    },
    neighborhood: { carrying: number({ min: 0, max: 1 }, 0) },
  },
});
player.on("pick", sequence(player.state.neighborhood.carrying.set(1), player.state.local.picks.add(1)));
const near = player.input("score", { lit: player.far.sum(player.state.neighborhood.carrying),
  mine: observe.global(game.state.global.teams.get(player.params.team).points), speed: event.u32(1, 300) });
player.on(near, sequence(game.state.global.teams.get(player.params.team).points.add(1), game.state.global.best.max(near.speed)))
  .precondition(all(near.lit.atLeast(1), player.state.local.finished.atMost(0)));
player.on("claim", claim.send({ team: player.params.team }))
  .precondition(game.state.global.teams.get(player.params.team).points.atLeast(10));
const celebrate = player.timer("celebrate");
player.on(won, sequence(player.state.local.finished.set(1), celebrate.start(1000)));
player.on(celebrate, player.state.local.cheer.set(1));
export default definePackage({ root: "partial", classes: [player] });
`;
