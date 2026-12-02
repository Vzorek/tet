# Mini-root solo regression

A runtime JS package with guarded scalar events and a stable counter. It
declares no root, so the build marks it `mini`. `bayou_node_tests` plays it on a
board in a mini-root session for hundreds of events across restarts: the board
commits and compacts its own history without an archive. See
[runtime sessions](../../../docs/runtime.md#mini-root-sessions).
