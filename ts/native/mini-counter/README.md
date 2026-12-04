# Smallest mini game

One `player` class whose `discover` button counts in a `local.GCounter`, which in a mini
game is an ordinary local word with a single writer. The package derives as mini
(execution ABI 2), so boards play it on the mini runtime (`MiniRun`): each discovery is an
`E` record in the board's device journal; besides run control and the cache, the board
sends only the state carrier's `0xc0` frames.
The C++ suites use it as the plain mini package: `node_loading_tests` and
`node_loading_schwi_tests` load and play it, and `bayou_node_tests` checks that a mini
root hosts it. See
[mini-root games](../../../docs/mini-root-games.md#local-state-and-journal).
