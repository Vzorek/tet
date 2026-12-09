#include "../devices/rg_box/shell.hpp"
#include <cassert>
#include <map>
#include <iostream>

using namespace bricks::tet::rg_box;

int main() {
    assert(status_height == 20 && game_height == 220);
    ShellState native{.identity = "aabbcc", .firmware = "test", .phase = Phase::Running,
                      .online = true, .game_seconds = 125};
    StatusContribution game;
    assert(status_center(native, game) == "02:05");
    game.countdown_seconds = 9;
    assert(status_center(native, game) == "00:09");
    native.phase = Phase::Paused;
    assert(status_center(native, game) == "P 00:09");
    native.phase = Phase::Error;
    assert(status_center(native, game) == "ERROR"); // A game cannot conceal a native failure with a countdown.
    native.phase = Phase::Loading;
    assert(status_center(native, game) == "Loading");
    native.phase = Phase::Unassigned;
    assert(status_center(native, game) == "Unassigned");
    assert(mm_ss(0) == "00:00");
    assert(mm_ss(UINT32_MAX) == "71582788:15");

    struct Peer { bool is_root; std::uint64_t heard_ms; };
    std::map<std::uint64_t, Peer> peers{{1, {true, 1000}}, {2, {false, 31'000}}, {3, {true, 30'000}}};
    assert(root_online(true, 0, peers, 100'000));
    assert(root_online(false, 0, peers, 31'001));
    assert(root_online(false, 1, peers, 31'000));
    assert(!root_online(false, 1, peers, 31'001)); // Another root cannot stand in for the selected root.
    assert(!root_online(false, 2, peers, 31'001));
    assert(!root_online(false, 3, peers, 29'999));
    assert(!root_online(false, 0, std::map<std::uint64_t, Peer>{}, 1000));
    std::cout << "rg_box shell tests passed\n";
}
