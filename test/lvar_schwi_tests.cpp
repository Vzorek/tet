#include "support/lvar_schwi_fixture.hpp"

#include <algorithm>
#include <array>

using namespace bricks::tet::test;

static void pushes_unlock_over_multiple_hops() {
    std::array<std::size_t, 3> order{0, 1, 2};
    do {
        Game game;
        // Adjacent devices are reachable; endpoints cannot communicate directly.
        // No gossip in this scenario: delivery must come from immediate pushes.
        game.sim.at(1ms, game.nodes[order[0]], Press{});
        game.sim.at(20ms, game.nodes[order[1]], Press{});
        game.run_until(40ms);
        require(!game.door().unlocked, "two distinct buttons must leave the door locked");
        game.sim.at(41ms, game.nodes[order[2]], Press{});
        game.run_until(41ms);
        require(!game.door().unlocked, "a remote press must not bypass radio delay");
        game.run_until(60ms);
        game.require_converged();
        require(game.door().unlock_transitions == 1, "door must unlock exactly once");
    } while (std::next_permutation(order.begin(), order.end()));
}

static void partition_heals_through_gossip() {
    Game game{65, {0, 8, 64}};
    // Two disconnected groups: north/south and west/door. Each group retains
    // its contributions; neither can establish the complete threshold.
    game.sim.set_position(game.nodes[2], {.x = 100.0, .y = 0.0});
    game.sim.set_position(game.nodes[3], {.x = 105.0, .y = 0.0});
    for (std::size_t i = 0; i < 3; ++i)
        game.sim.at(1ms, game.nodes[i], Press{});

    game.gossip_between(20ms, 80ms);
    game.run_until(100ms);
    for (const auto node : game.nodes)
        require(!game.sim.state(node).unlocked, "a partition must not manufacture missing presses");

    game.sim.set_position(game.nodes[2], {.x = 10.0, .y = 0.0});
    game.sim.set_position(game.nodes[3], {.x = 15.0, .y = 0.0});
    game.run_until(120ms);
    require(!game.door().unlocked, "restoring reachability alone does not deliver previously lost pushes");
    game.gossip_between(121ms, 181ms);
    game.run_until(200ms);
    game.require_converged();
    require(game.door().unlock_transitions == 1, "healing must unlock the door once");
}

static void gossip_repairs_lost_pushes() {
    Game game;
    game.door().drop_radio = true;
    for (std::size_t i = 0; i < 3; ++i)
        game.sim.at(1ms, game.nodes[i], Press{});

    game.run_until(40ms);
    require(game.door().dropped_radio_packets > 0, "loss injection must actually discard radio traffic");
    require(!game.door().unlocked, "a device that missed every push must remain locked");
    game.door().drop_radio = false;
    game.run_until(60ms);
    require(!game.door().unlocked, "lost packets must not magically reappear");
    game.gossip_between(61ms, 101ms);
    game.run_until(120ms);
    game.require_converged();
}

static void duplicate_and_invalid_messages_cannot_unlock_early_or_relock() {
    Game game;
    for (int time = 1; time < 10; ++time)
        game.sim.at(std::chrono::milliseconds{time}, game.nodes[0], Press{});

    game.sim.at(12ms, game.nodes[0], SendPayload{.bytes = {1, 3}});    // Member outside the universe.
    game.sim.at(13ms, game.nodes[0], SendPayload{.bytes = {2, 0x80}}); // Invalid padding.
    game.sim.at(14ms, game.nodes[0], SendPayload{.bytes = {2}});       // Truncated snapshot.
    game.sim.at(15ms, game.nodes[0], SendPayload{.bytes = {99, 7}});   // Unknown operation.
    game.run_until(40ms);
    require(!game.door().unlocked, "repeated presses of one button must not satisfy all three");
    require(game.door().duplicates >= 8, "fresh packets must exercise LVar duplicate handling");
    require(game.door().rejected == 4, "all malformed messages must reach the door and be rejected");

    game.sim.at(41ms, game.nodes[1], Press{});
    game.sim.at(42ms, game.nodes[2], Press{});
    game.run_until(60ms);
    game.require_converged();
    // An old empty snapshot arrives after complete state, followed by retries.
    game.sim.at(61ms, game.nodes[0], SendPayload{.bytes = {2, 0}});
    game.sim.at(62ms, game.nodes[0], Press{});
    game.gossip_between(81ms, 121ms);
    game.run_until(140ms);
    game.require_converged();
    require(game.door().unlock_transitions == 1, "duplicate and stale data must never relock the door");
}

int main() {
    pushes_unlock_over_multiple_hops();
    partition_heals_through_gossip();
    gossip_repairs_lost_pushes();
    duplicate_and_invalid_messages_cannot_unlock_early_or_relock();
    std::cout << "Schwi LVar scenarios passed\n";
}
