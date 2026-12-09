#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
namespace bricks::admin {
struct Setup {
    std::string id, name, game, assignments;
    std::string cards{}; ///< Card rows, one `[uid=…] [colour=…] [marking=…] class [key=value ...]` per line.
    std::uint32_t revision = 0;
};
struct Association {
    std::string root, session, run, game, setup;
};
struct Session {
    std::string id, name, seed;
    Setup setup;
    std::vector<Association> associations;
};
struct State {
    std::uint32_t revision = 0, next_id = 1;
    std::vector<Setup> setups;
    std::vector<Session> sessions;
};
struct Result {
    int status = 200;
    bool changed = false;
    std::string error, snapshot, body, artifact;
};
/// Pure transaction: validate the persisted snapshot and command, return a proposed replacement.
/// Host must serialize load/execute/commit and acknowledge only after durable commit succeeds.
/// Snapshot is bounded hex-encoded binary, command is URL-encoded form data. Empty snapshot = new workspace.
Result execute(std::string_view snapshot, std::string_view command);
std::string response(const Result& result);
} // namespace bricks::admin
