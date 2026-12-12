# Scheduled events

An event schedules a follow-up at its own recorded game time plus a delay, and the
owner's device submits it when its game time gets there ([scheduled
events](../../../docs/rules.md)). An event made during a pause its device had not
heard of is skipped.

It keeps `corrections: "liveCorrections"`: `bayou_node_tests` uses it
to cover a game whose skipped events are skipped whole and whose root submits
an event into a device's history while the session is not paused, with the root's game
time. Only `"liveCorrections"` has both; under `"pausedCorrectionsOnly"` a skipped event keeps its final part
(here the due time it schedules) and the root writes no device's history. Its merge
actions reschedule, which writes a local due field, as only `"liveCorrections"` allows. See
[remote reconciliation](../../../docs/state.md).
