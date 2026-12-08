# Scheduled events

An event schedules a follow-up at its own recorded game time plus a delay, and the
owner's device submits it when its game time gets there ([scheduled
events](../../../docs/game-time.md#scheduled-events)). The pausable build
(`schedule-pausable`) also skips events made during a pause.

It keeps `remoteReconciliation: "always"`: `bayou_node_tests` uses its pausable build
to cover a pausable game whose skipped events are skipped whole and whose root submits
an event into a device's history while the run is not paused, with the root's game
time. Only `"always"` has both; under `"never"` a skipped event keeps its final part
(here the due time it schedules) and the root writes no device's history. Its merge
actions reschedule, which writes a local due field, as only `"always"` allows. See
[remote reconciliation](../../../docs/neighborhood-interactions.md#remote-reconciliation).
