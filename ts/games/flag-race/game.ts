import { definePackage, deviceClass, event, setup, all, keyed, number, oneOf, Sum, defineGame } from "../authoring.js";

// An example game with a partial root (README.md): teams race for points. A player device picks up the flag, which its
// neighbours see; a player device that scores with a carrier anywhere in reach (`far`) adds a point to its team. Once its team has 10
// points a player device claims the win with a request; the game's rule lets the first claim to arrive win, and every
// device reacts to the one `won`. The organizer's `award`, an event of the game, gives a team 5 points and announces it.
// The setup names the teams, 2 to 8 of them.
const teamNames = setup.names({ min: 2, max: 8 });

export const game = defineGame({
  state: {
    local: {
      open: number({ min: 0, max: 1 }, 1),            // 1 until a team has won
      awards: number({ min: 0, max: 1000 }, 0),       // awards the organizer gave; the timeline holds about 135
    },
    global: { teams: keyed({ points: Sum() }, teamNames) },
  },
});
const { teams } = game.state.global;

export const won = game.timelineEvent("won", { team: event.key(teamNames) }, { once: true });
export const bonus = game.timelineEvent("bonus", { team: event.key(teamNames), n: event.u32(0, 1000) });
export const claim = game.request("claim", { team: event.key(teamNames) });
game.on(claim, [game.state.local.open.set(0), won.send({ team: claim.data.team })])
  .precondition(all(game.state.local.open.atLeast(1), teams.get(claim.data.team).points.atLeast(10)));

// The organizer's button on the root; it works while paused too. Each award pushes a bonus, so the timeline bounds the
// awards: it holds about 135 bonuses (GAME1015), and once it is full the root refuses more, long before `awards`
// reaches its maximum.
const awarded = game.input("award", { team: event.key(teamNames) });
game.on(awarded, [game.state.local.awards.add(1), teams.get(awarded.team).points.add(5),
    bonus.send({ team: awarded.team, n: game.state.local.awards })]);

export const player = deviceClass({
  name: "player",
  params: { team: setup.key(teamNames) },
  state: {
    local: {
      finished: number({ min: 0, max: 1 }, 0),
      winner: oneOf(teamNames),                       // the team that won, once finished
      bonuses: number({ min: 0, max: 1000 }, 0),      // bonus timeline events applied
      last: number({ min: 0, max: 1000 }, 0),         // the awards before the last bonus applied
    },
    neighborhood: { carrying: number({ min: 0, max: 1 }, 0) },
  },
});
player.on("pick", player.state.neighborhood.carrying.set(1));
player.on("score", teams.get(player.params.team).points.add(1))
  .precondition(all(player.far.sum(player.state.neighborhood.carrying).atLeast(1), player.state.local.finished.atMost(0)));
player.on("claim", claim.send({ team: player.params.team }))
  .precondition(teams.get(player.params.team).points.atLeast(10));
player.on(won, [player.state.local.finished.set(1), player.state.local.winner.set(won.data.team)]);
player.on(bonus, [player.state.local.bonuses.add(1), player.state.local.last.set(bonus.data.n)]);

export default definePackage({ classes: [player], root: "partial",
  adapters: {
    player: { generic: "./player-generic.ts", semaphore: "./player-console.ts", logic: "./player-logic.ts",
      robodeck: "./player-robodeck.ts" },
    game: { generic: "./game-generic.ts", semaphore: "./game-console.ts" },
  } });
