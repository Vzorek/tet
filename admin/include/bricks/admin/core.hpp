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
    std::uint32_t revision = 0;
    std::string info{}; ///< The game's values, `key=value ...`, which every class reads (`defineGameParams`).
};
struct Association {
    std::string root, session, run, game, setup;
};
struct Session {
    std::string id, name, seed;
    Setup setup;
    std::vector<Association> associations;
};
/// A static device the organizer placed on the playing field: its 12-hex-digit id and its place, each coordinate in
/// ten-thousandths of the field's width and height from its top left (admin/docs/live-view.md#where-the-map-is-kept).
struct Placement {
    std::string device;
    std::uint32_t x = 0, y = 0;
};
/// A playing field: placed devices and an optional background image (its media type and bytes). A map is its own
/// object, usable with any setup (admin/docs/live-view.md#where-the-map-is-kept).
struct Map {
    std::string id, name;
    std::vector<Placement> placements;
    std::string image_type, image;
};
/// The field names of one game build, as the build's `names.txt` gives them, kept for the game's object id (16 hex
/// digits) (admin/docs/live-view.md#where-the-names-come-from).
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
