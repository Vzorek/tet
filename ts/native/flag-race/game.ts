import { definePackage, DeviceClass, object, local, neighborhood, environment, event, observe, setup, all, sequence }
  from "../authoring.js";

// The example of tet/docs/partial-root-games.md (step 9): two teams race for points. A player device picks up the flag, which
// its neighbours see; a player device that scores next to a flag carrier adds a point to its team's LVar. Once its team has
// 10 points a player device claims the win with a request; the referee's rule lets the first claim to arrive win, and every
// device reacts to the one `won`. The organizer's `award`, a root event, gives a team 5 points and announces it.
const teams = { values: { red: 0, blue: 1 } } as const;

export const referee = new DeviceClass("referee", {
  state: object({
    open: local.number({ min: 0, max: 1 }, 1),            // 1 until a team has won
    points: environment.KeyedCounter("team", teams),       // LVar: points per team
    awards: local.number({ min: 0, max: 1000 }, 0),       // awards the organizer gave
  }),
}, { singleton: true });

export const won = referee.timelineEvent("won", { team: event.u32(0, 1) }, { once: true });
export const bonus = referee.timelineEvent("bonus", { team: event.u32(0, 1), n: event.u32(0, 1000) });
const claimed = event.capture({ team: event.u32(0, 1) });
export const claim = referee.request("claim", claimed,
  all(referee.state.open.atLeast(1), referee.state.points.at(claimed.team).atLeast(10)),
  sequence(referee.state.open.set(0), won.push({ team: claimed.team })));

// The organizer's button on the root; it works while paused too.
const awarded = event.capture({ team: event.u32(0, 1) });
referee.registerEvent("award", awarded, referee.state.awards.atMost(999),
  sequence(referee.state.awards.add(1), referee.state.points.add(awarded.team, 5),
    bonus.push({ team: awarded.team, n: referee.state.awards })));

export const player = new DeviceClass("player", {
  info: object({ team: local.number({ min: 0, max: 1 }, setup.fromBundle("team", teams)) }),
  state: object({
    carrying: neighborhood.number({ min: 0, max: 1 }, 0),
    finished: local.number({ min: 0, max: 1 }, 0),
    winner: local.number({ min: 0, max: 1 }, 0),
    bonuses: local.number({ min: 0, max: 1000 }, 0),      // bonus timeline events applied
    last: local.number({ min: 0, max: 1000 }, 0),         // the awards before the last bonus applied
  }),
});
player.registerEvent("pick", player.state.carrying.set(1));
const near = event.capture({ lit: observe.neighborhood.sum(player.state.carrying) });
player.registerEvent("score", near, all(near.lit.atLeast(1), player.state.finished.atMost(0)),
  referee.state.points.add(player.info.team, 1));
player.registerEvent("claim", referee.state.points.at(player.info.team).atLeast(10),
  claim.send({ team: player.info.team }));
player.on(won, sequence(player.state.finished.set(1), player.state.winner.set(won.data.team)));
player.on(bonus, player.state.bonuses.atMost(999),
  sequence(player.state.bonuses.add(1), player.state.last.set(bonus.data.n)));

export default definePackage({ classes: [referee, player], root: "partial",
  adapters: {
    player: { generic: "./player-generic.ts", "c3-console": "./player-console.ts" },
    referee: { generic: "./referee-generic.ts", "c3-console": "./referee-console.ts" },
  } });
