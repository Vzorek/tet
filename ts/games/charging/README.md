# Charging

The example game of [neighborhood interactions](../../../docs/neighborhood-interactions.md#what-exists-today)
in a game with a partial root: neighbor bindings, how old a neighborhood read is, and
entering and leaving. A `base` (the root) counts arrivals in an environment counter.
A `charger` advertises whether it is `open` and its `level`; its buttons close, open and
boost it. A `player` docks when an open charger comes near (`onEnter` "arrive": counts
`docked`, keeps the charger's owner id in `station`, adds an arrival) and undocks when it
leaves (`onLeave` "depart"); `draw` adds the level of the nearest open charger heard in the
last 10 s to its `charge`; `survey` keeps the best level in reach, every charger heard in
the last 10 s.

Chargers advertise every second and leave after 4 s unheard; the `generic` device type's
thresholds are −34 dBm (touch) and −42 dBm (near), 1 m and 3 m in the Schwi field of
`charging_schwi_tests`. Device adapters: `generic` for host tests.

`test/neighbor-bindings.test.ts` checks the build; `partial_neighbor_tests` runs the
player's own play; `charging_schwi_tests` plays it over Schwi.
