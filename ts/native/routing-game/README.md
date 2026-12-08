# Routing game

The routing game after the original ([routing game](../../../docs/routing-game.md)), its
trucks [guests](../../../docs/guests.md) on NTAG213 cards.

It keeps `remoteReconciliation: "always"`: the round ends when the root pauses the run,
and a visit a device made after that, unaware, must not count at all, as in the
original game. With `pausedEvents: "discard"` only `"always"` skips such an event
whole; under `"never"` a skipped event keeps its final part, its
writes to the router's own fields ([remote reconciliation](../../../docs/neighborhood-interactions.md#remote-reconciliation)).
