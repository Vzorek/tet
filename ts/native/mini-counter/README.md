# Control-only mini-root regression

This monotonic counter game is compiled as a runtime JS package. `bayou_node_tests`
loads it through the cache, checks mini-root run control without an archive provider,
and plays past the eight-record working window: the board commits its own history
and sends no history traffic. See [runtime sessions](../../../docs/runtime.md#mini-root-sessions).
