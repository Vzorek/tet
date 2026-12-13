#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
namespace bricks::admin {
/// A stored workspace snapshot's hex size limit; hosts refuse a larger file before decoding it.
inline constexpr std::size_t snapshot_limit = 262144;
/// A workspace command's size limit: a map's background image travels as hex.
inline constexpr std::size_t command_limit = 73728;
struct Setup {
    std::string id, name, game;
    std::string assignments{}; ///< Device rows, one `MAC|name=NAME [class] [key=value ...]` per line.
    std::string cards{};       ///< Card rows, one `[uid=…] [colour=…] [marking=…] class [key=value ...]` per line.
    std::uint32_t revision = 0; ///< Counts its saves in this workspace; the root never sees it.
    std::string info{}; ///< The game's values, `key=value ...`, which every class reads (`defineGameParams`).
    std::uint16_t number = 0; ///< The number the root stores it under, which the organizer chooses (docs/sessions.md).
    /// Map icons of its devices, one `MAC ICON #RRGGBB` per line: only the admin page reads them, the root never sees them
    /// (docs/admin.md#map-icons).
    std::string icons{};
};
/// A session played on a root: the root's MAC, the session's number there, its game's id and its setup's number, as hex.
struct Association {
    std::string root, session, game, setup;
};
struct Session {
    std::string id, name, seed;
    Setup setup;
    std::vector<Association> associations;
};
/// A playing field: an optional background image (its media type and bytes). Which devices stand where on the map of
/// that name is in a setup on the root (docs/admin-internals.md).
struct Map {
    std::string id, name;
    std::string image_type, image;
};
/// The field names of one game build, as the build's `names.txt` gives them, kept for the game's object id (16 hex
/// digits) (docs/admin-internals.md).
struct Names {
    std::string game, text;
};
struct State {
    std::uint32_t revision = 0, next_id = 1;
    std::vector<Setup> setups;
    std::vector<Session> sessions;
    std::vector<Map> maps;
    std::vector<Names> names;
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
