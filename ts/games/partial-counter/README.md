# Smallest game with a partial root

One `player` class whose `discover` button counts in a `local.GCounter`, which in a game with a
partial root is an ordinary local word with a single writer. The package derives as partial
(execution ABI 2), so devices play it on the partial-root runtime (`PartialRun`): each discovery is an
`E` record in the device's journal; besides run control and the cache, the device
sends only the state carrier's `0xc0` frames.
The C++ suites use it as the plain partial-root package: `node_loading_tests` and
`node_loading_schwi_tests` load and play it, and `bayou_node_tests` checks that a partial
root hosts it. See
[games with a partial root](../../../docs/partial-root-games.md#local-state-and-journal).
