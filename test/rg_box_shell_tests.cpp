#include "../devices/rg_box/shell.hpp"
#include <cstdlib>
#include <source_location>
#include <map>
#include <iostream>

namespace {

/// Checks `condition` in every build type, unlike assert, which NDEBUG removes.
void require(bool condition, std::source_location where = std::source_location::current()) {
    if (!condition) {
        std::cerr << where.file_name() << ':' << where.line() << ": check failed\n";
        std::abort();
    }
}

} // namespace

using namespace bricks::tet::rg_box;

int main() {
    require(status_height == 20 && game_height == 220);
    ShellState native{.identity = "aabbcc", .firmware = "test", .phase = Phase::Running,
                      .online = true, .game_seconds = 125};
    StatusContribution game;
    require(status_center(native, game) == "02:05");
    game.countdown_seconds = 9;
    require(status_center(native, game) == "00:09");
    native.phase = Phase::Paused;
    require(status_center(native, game) == "P 00:09");
    native.phase = Phase::Error;
    require(status_center(native, game) == "ERROR"); // A game cannot conceal a native failure with a countdown.
    native.phase = Phase::Loading;
    require(status_center(native, game) == "Loading");
    native.phase = Phase::Unassigned;
    require(status_center(native, game) == "Unassigned");
    native.blink = true;
    require(status_center(native, game) == "<<<<  >>>>"); // The organizer looks for it.
    native.blink = false;
    native.confirming = true;
    require(status_center(native, game) == "ROOT"); // It has just become the root.
    native.confirming = false;
    require(status_colour(native) == 0 && status_identity(native, game) == "aabbcc");
    native.root = true;
    require(status_colour(native) == 0xc05000 && status_identity(native, game) == "ROOT aabbcc");
    game.label = "Truck";
    require(status_identity(native, game) == "ROOT Truck"); // A game's label cannot hide that it is the root.
    native.blink = true;
    require(status_colour(native) == 0x0060ff);
    require(mm_ss(0) == "00:00");
    require(mm_ss(UINT32_MAX) == "71582788:15");

    struct Peer { bool is_root; std::uint64_t heard_ms; };
    std::map<std::uint64_t, Peer> peers{{1, {true, 1000}}, {2, {false, 31'000}}, {3, {true, 30'000}}};
    require(root_online(true, 0, peers, 100'000));
    require(root_online(false, 0, peers, 31'001));
    require(root_online(false, 1, peers, 31'000));
    require(!root_online(false, 1, peers, 31'001)); // Another root cannot stand in for the selected root.
    require(!root_online(false, 2, peers, 31'001));
    require(!root_online(false, 3, peers, 29'999));
    require(!root_online(false, 0, std::map<std::uint64_t, Peer>{}, 1000));
    std::cout << "rg_box shell tests passed\n";
}
