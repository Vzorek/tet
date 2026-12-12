import { definePackage, deviceClass, local, neighborhood, environment, event, setup, all }
  from "../authoring.js";

// The example of docs/rules.md (step 9): two teams race for points. A player device picks up the flag, which
// its neighbours see; a player device that scores next to a flag carrier adds a point to its team's LVar. Once its team has
// 10 points a player device claims the win with a request; the referee's rule lets the first claim to arrive win, and every
// device reacts to the one `won`. The organizer's `award`, a root event, gives a team 5 points and announces it.
const teams = { values: { red: 0, blue: 1 } } as const;

export const referee = deviceClass({
  name: "referee", singleton: true,
  state: {
    open: local.number({ min: 0, max: 1 }, 1),            // 1 until a team has won
    points: environment.KeyedCounter("team", teams),       // LVar: points per team
    awards: local.number({ min: 0, max: 1000 }, 0),       // awards the organizer gave
  },
});

export const won = referee.timelineEvent("won", { team: event.u32(0, 1) }, { once: true });
export const bonus = referee.timelineEvent("bonus", { team: event.u32(0, 1), n: event.u32(0, 1000) });
export const claim = referee.request("claim", { team: event.u32(0, 1) });
referee.on(claim, [referee.state.open.set(0), won.send({ team: claim.data.team })])
  .precondition(all(referee.state.open.atLeast(1), referee.state.points.at(claim.data.team).atLeast(10)));

// The organizer's button on the root; it works while paused too.
const awarded = referee.input("award", { team: event.u32(0, 1) });
referee.on(awarded, [referee.state.awards.add(1), referee.state.points.add(awarded.team, 5),
    bonus.send({ team: awarded.team, n: referee.state.awards })])
  .precondition(referee.state.awards.atMost(999));

export const player = deviceClass({
  name: "player",
  params: { team: setup.number({ min: 0, max: 1 }, teams) },
  state: {
    carrying: neighborhood.number({ min: 0, max: 1 }, 0),
    finished: local.number({ min: 0, max: 1 }, 0),
    winner: local.number({ min: 0, max: 1 }, 0),
    bonuses: local.number({ min: 0, max: 1000 }, 0),      // bonus timeline events applied
    last: local.number({ min: 0, max: 1000 }, 0),         // the awards before the last bonus applied
  },
});
player.on("pick", player.state.carrying.set(1));
player.on("score", referee.state.points.add(player.params.team, 1))
  .precondition(all(player.far.sum(player.state.carrying).atLeast(1), player.state.finished.atMost(0)));
player.on("claim", claim.send({ team: player.params.team }))
  .precondition(referee.state.points.at(player.params.team).atLeast(10));
player.on(won, [player.state.finished.set(1), player.state.winner.set(won.data.team)]);
player.on(bonus, [player.state.bonuses.add(1), player.state.last.set(bonus.data.n)])
  .precondition(player.state.bonuses.atMost(999));

export default definePackage({ classes: [referee, player], root: "partial",
  adapters: {
    player: { generic: "./player-generic.ts", semaphore: "./player-console.ts", logic2: "./player-logic2.ts",
      robodeck: "./player-robodeck.ts" },
    referee: { generic: "./referee-generic.ts", semaphore: "./referee-console.ts" },
  } });
