import {
  definePackage, DeviceClass, object, local, neighborhood, environment, event, observe, neighbor, present, all, seconds, self, guards,
} from "../authoring.js";

// Neighbor bindings, stale reads, and entering and leaving (tet/docs/neighborhood-interactions.md), loosely after the original GhostBuster's chargers,
// not a port of them (tet/docs/ghostbuster-game.md). A charger advertises whether it is open and how much charge a draw gives. A player docks when an
// open charger comes near (`arrive`, counted on the base's `arrivals` LVar too) and undocks when it leaves (`depart`).
// Its button draws charge from the nearest open charger heard in the last 10 s; another draws only from the charger it
// last docked at, which a device id field keeps (`home`); a third notes the best level in reach, if every charger it
// counts was heard in the last 10 s. A charger may name its warden, a device id it advertises in six bytes, which a
// player copies from the charger it binds (`watch`). Its fields take every width (tet/docs/state-layout.md#widths): a
// u8, u16s, a u32 and device ids.
export const base = new DeviceClass("base", {
  state: object({ arrivals: environment.GCounter() }),
}, { singleton: true });

export const charger = new DeviceClass("charger", {
  state: object({
    open: neighborhood.number({ min: 0, max: 1 }, 1),
    level: neighborhood.number({ min: 0, max: 100 }, 10), // charge one draw gives
    warden: neighborhood.device(), // the charger itself, once it guards
    welcomed: local.number({ min: 0, max: 1000 }, 0), // chargers that came near, counted by the lower id of each pair
  }),
});
charger.onEnter(charger.near, self => guards([self.state.welcomed.atMost(999), self.state.welcomed.add(1)]));
charger.registerEvent("guard", charger.state.warden.absent(), charger.state.warden.set(self.id));
charger.registerEvent("close", charger.state.open.atLeast(1), charger.state.open.set(0));
charger.registerEvent("open", charger.state.open.atMost(0), charger.state.open.set(1));
charger.registerEvent("boost", charger.state.level.atMost(90), charger.state.level.add(10));

export const player = new DeviceClass("player", {
  state: object({
    charge: local.number({ min: 0, max: 1000 }, 0),
    docked: local.number({ min: 0, max: 1000 }, 0),   // arrivals at an open charger
    undocked: local.number({ min: 0, max: 1000 }, 0), // departures from one
    station: local.device(), // the charger last docked at
    best: local.number({ min: 0, max: 100 }, 0),      // the best level last surveyed
    drawn: local.number({ min: 0, max: 100000 }, 0),  // all the charge drawn
    ward: local.device(), // the warden a charger advertised
  }),
});

const dock = charger.near.where(charger.state.open.atLeast(1));
// A player's first three arrivals count on the base, later ones only on the player; its first two departures and the
// rest are separate events, so its journal tells them apart. Each arm is an event of its own.
player.onEnter(dock, (self, station) => guards(
  [self.state.docked.atMost(2),
    [self.state.docked.add(1), self.state.station.set(station.id), base.state.arrivals.add(1)]],
  [self.state.docked.atMost(999), [self.state.docked.add(1), self.state.station.set(station.id)]]));
player.onLeave(dock, self => guards([self.state.undocked.atMost(1), self.state.undocked.add(1)],
  [self.state.undocked.atMost(999), self.state.undocked.add(1)]));

const plug = neighbor(charger, { where: charger.state.open.atLeast(1) });
player.registerEvent("draw", plug,
  all(present(plug), plug.state.level.heardWithin(seconds(10)), player.state.charge.atMost(900)),
  [player.state.charge.add(plug.state.level), player.state.drawn.add(plug.state.level)]);
player.registerEvent("home", plug,
  all(present(plug), player.state.station.is(plug.id), plug.state.level.heardWithin(seconds(10)),
    player.state.charge.atMost(900)),
  [player.state.charge.add(plug.state.level), player.state.drawn.add(plug.state.level)]);

const around = event.capture({ level: observe.neighborhood.max(charger.state.level) });
player.registerEvent("watch", plug, all(present(plug), player.state.ward.absent()),
  player.state.ward.set(plug.state.warden));

player.registerEvent("survey", around, all(around.level.atLeast(1), around.level.heardWithin(seconds(10))),
  player.state.best.set(around.level));

export default definePackage({ classes: [base, charger, player], root: "partial",
  neighborhood: {
    advertiseEvery: seconds(1), leaveAfter: seconds(4),
    distance: { generic: { touch: -34, near: -42 } }, // up to 1 m and 3 m in charging_schwi_tests' field
  },
  adapters: { charger: { generic: "./charger-generic.ts" }, player: { generic: "./player-generic.ts" } } });
