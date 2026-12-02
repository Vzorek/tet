# Control-only mini-root regression

This monotonic counter game is compiled as a runtime JS package. `bayou_node_tests`
loads it through the cache, checks mini-root run control without an archive provider,
and fills the device history to verify backpressure without fabricated commitment
or futile history traffic. See [runtime sessions](../../../docs/runtime.md).
