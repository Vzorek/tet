import { configuredChoice, defineDeviceClass, render } from '../../interface';
import type { Output } from '../../interface';
import type { BadgeEvent, BadgeOutput } from '../shared/contracts';
import { filled, lit, measured, rank, route, saved, state, teams, trained, warned } from '../shared/state';

// Carried by a player. The player's rank belongs to this badge.
const team = configuredChoice('team', teams);
const badge = defineDeviceClass('badge', { events: ['becameScout', 'becameRanger'] satisfies readonly BadgeEvent[] });
badge.on('becameScout', state[team].scouts.reach(rank.scout));
badge.on('becameRanger', state[team].scouts.reach(rank.ranger));
badge.render({
  sandbags: render.choose(filled(team), true, false),
  beacons: render.choose(lit(team), true, false),
  trained: render.choose(trained(team), true, false),
  route: render.choose(route, true, false),
  water: render.choose(measured, true, false),
  warned: render.choose(warned, true, false),
  saved: render.choose(saved, true, false),
} satisfies { [K in keyof BadgeOutput]: Output<BadgeOutput[K]> });
