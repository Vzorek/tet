import { definePackage, deviceClass, all, seconds, self, guards, GCounter, device, number } from "../authoring.js";

// Neighbor bindings, stale reads, and entering and leaving (docs/rules.md), loosely after the original GhostBuster's chargers,
// not a port of them. A charger advertises whether it is open and how much charge a draw gives. A player docks when an
// open charger comes near (`arrive`, counted on the base's `arrivals` LVar too) and undocks when it leaves (`depart`).
// Its button draws charge from the nearest open charger heard in the last 10 s; another draws only from the charger it
// last docked at, which a device id field keeps (`home`); a third notes the best level in reach, if every charger it
// counts was heard in the last 10 s. A charger may name its warden, a device id it advertises in six bytes, which a
// player copies from the charger it binds (`watch`). Its fields take every width (docs/storage.md): a
// u8, u16s, a u32 and device ids.
export const base = deviceClass({
  name: "base", singleton: true,
  state: { environment: { arrivals: GCounter() } },
});

export const charger = deviceClass({
  name: "charger",
  state: {
    local: {
      welcomed: number({ min: 0, max: 1000 }, 0), // chargers that came near, counted by the lower id of each pair
    },
    neighborhood: {
      open: number({ min: 0, max: 1 }, 1),
      level: number({ min: 0, max: 100 }, 10), // charge one draw gives
      warden: device(), // the charger itself, once it guards
    },
  },
});
charger.onEnter(charger.near, self => guards().when(self.state.local.welcomed.atMost(999), self.state.local.welcomed.add(1)));
charger.on("guard", charger.state.neighborhood.warden.set(self.id)).precondition(charger.state.neighborhood.warden.absent());
charger.on("close", charger.state.neighborhood.open.set(0)).precondition(charger.state.neighborhood.open.atLeast(1));
charger.on("open", charger.state.neighborhood.open.set(1)).precondition(charger.state.neighborhood.open.atMost(0));
charger.on("boost", charger.state.neighborhood.level.add(10)).precondition(charger.state.neighborhood.level.atMost(90));

export const player = deviceClass({
  name: "player",
  state: { local: {
    charge: number({ min: 0, max: 1000 }, 0),
    docked: number({ min: 0, max: 1000 }, 0),   // arrivals at an open charger
    undocked: number({ min: 0, max: 1000 }, 0), // departures from one
    station: device(), // the charger last docked at
    best: number({ min: 0, max: 100 }, 0),      // the best level last surveyed
    drawn: number({ min: 0, max: 100000 }, 0),  // all the charge drawn
    ward: device(), // the warden a charger advertised
  } },
});

const dock = charger.near.where(charger.state.neighborhood.open.atLeast(1));
// A player's first three arrivals count on the base, later ones only on the player; its first two departures and the
// rest are separate events, so its journal tells them apart. Each arm is an event of its own.
player.onEnter(dock, (self, station) => guards()
  .when(self.state.local.docked.atMost(2),
    [self.state.local.docked.add(1), self.state.local.station.set(station.id), base.state.environment.arrivals.add(1)])
  .when(self.state.local.docked.atMost(999), [self.state.local.docked.add(1), self.state.local.station.set(station.id)]));
player.onLeave(dock, self => guards().when(self.state.local.undocked.atMost(1), self.state.local.undocked.add(1))
  .when(self.state.local.undocked.atMost(999), self.state.local.undocked.add(1)));

const plug = charger.far.where(charger.state.neighborhood.open.atLeast(1));
player.on("draw", [player.state.local.charge.add(plug.state.level), player.state.local.drawn.add(plug.state.level)])
  .precondition(all(plug, plug.state.level.heardWithin(seconds(10)), player.state.local.charge.atMost(900)));
player.on("home", [player.state.local.charge.add(plug.state.level), player.state.local.drawn.add(plug.state.level)])
  .precondition(all(plug, player.state.local.station.is(plug.id), plug.state.level.heardWithin(seconds(10)),
    player.state.local.charge.atMost(900)));

const level = charger.far.max(charger.state.neighborhood.level);
player.on("watch", player.state.local.ward.set(plug.state.warden)).precondition(all(plug, player.state.local.ward.absent()));

player.on("survey", player.state.local.best.set(level)).precondition(all(level.atLeast(1), level.heardWithin(seconds(10))));

export default definePackage({ classes: [base, charger, player], root: "partial",
  neighborhood: {
    advertiseEvery: seconds(1), leaveAfter: seconds(4),
    distance: { generic: { touch: -34, near: -42 } }, // up to 1 m and 3 m in charging_schwi_tests' field
  },
  adapters: { charger: { generic: "./charger-generic.ts" }, player: { generic: "./player-generic.ts" } } });
