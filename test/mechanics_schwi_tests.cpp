#include "../examples/expedition/state.hpp"
#include "support/schwi_common.hpp"

#include <algorithm>
#include <array>
#include <memory>

#include <limits>

namespace {

using namespace bricks::tet::test;
using bricks::tet::example::Expedition;
using bricks::tet::example::ExpeditionOutput;

struct Alarm {};
struct Visit {
    std::int64_t checkpoint;
};
struct Collect {
    std::uint64_t amount;
};
struct Sync {};
struct Contribution {
    std::uint8_t kind; // Fixture protocol: 1 flag, 2 maximum, 3 counter.
    GCounter::Writer writer;
    std::uint64_t value;
};

struct ExpeditionNode {
    GCounter::Writer writer;
    Expedition state;
    ExpeditionOutput output{};
    std::unique_ptr<SchwiTransport> transport;
    std::unique_ptr<Router> router;
    bool drop_radio = false;
    std::size_t dropped = 0;
    std::size_t rejected = 0;
    std::size_t duplicates = 0;

    explicit ExpeditionNode(std::uint8_t index)
        : writer(1000 + static_cast<GCounter::Writer>(index) * 100000),
          transport(std::make_unique<SchwiTransport>(SchwiAddress{.value = static_cast<std::uint8_t>(index + 1)})),
          router(std::make_unique<Router>(*transport)) {}

    void render() {
        const auto next = state.render();
        require(!output.alarm_on || next.alarm_on, "alarm cannot turn off after being established");
        require(!output.checkpoint_gate_open || next.checkpoint_gate_open, "checkpoint gate cannot relock");
        require(!output.supply_depot_open || next.supply_depot_open, "supply depot cannot relock");
        require(!output.extraction_ready || next.extraction_ready, "extraction cannot lose established prerequisites");
        output = next;
    }

    Change apply(Contribution contribution) {
        Change result = Change::Invalid;
        switch (contribution.kind) {
        case 1:
            if (contribution.value == 1)
                result = state.alarm.raise();

            break;
        case 2:
            if (contribution.value <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
                result = state.checkpoint.advance_to(static_cast<std::int64_t>(contribution.value));

            break;
        case 3:
            result = state.supplies.apply({.writer = contribution.writer, .total = contribution.value});
            break;
        }

        rejected += result == Change::Invalid;
        duplicates += result == Change::Unchanged;
        render();
        return result;
    }

    void bind(schwi::Context& ctx) {
        transport->bind(ctx);
        transport->register_callback([this](Packet packet) { router->handle_packet(packet); });
        router->register_callback([this](Packet packet) {
            if (packet.payload.size() != 17) {
                ++rejected;
                return;
            }

            Contribution contribution{.kind = packet.payload[0], .writer = 0, .value = 0};
            for (unsigned i = 0; i < 8; ++i) {
                contribution.writer |= static_cast<std::uint64_t>(packet.payload[1 + i]) << (8 * i);
                contribution.value |= static_cast<std::uint64_t>(packet.payload[9 + i]) << (8 * i);
            }

            apply(contribution);
        });
    }

    void send(Contribution contribution) {
        std::vector<std::uint8_t> bytes{contribution.kind};
        for (unsigned i = 0; i < 8; ++i)
            bytes.push_back(static_cast<std::uint8_t>(contribution.writer >> (8 * i)));

        for (unsigned i = 0; i < 8; ++i)
            bytes.push_back(static_cast<std::uint8_t>(contribution.value >> (8 * i)));

        router->send({.source = {},
                      .target = SchwiTransport::broadcast_address(),
                      .source_seq = 0,
                      .payload = std::move(bytes)});
    }

    void contribute(Contribution contribution) {
        require(apply(contribution) != Change::Invalid, "local event must produce a valid contribution");
        send(contribution);
    }
};

struct ExpeditionGame {
    schwi::Simulation sim{{.radio = {
                               .rssi_from_distance = [](double distance) { return -30.0 - distance; },
                               .reachability_threshold = -36.0,
                               .delivery_delay = 2ms,
                           }}};
    std::vector<schwi::TypedDeviceHandle<ExpeditionNode>> nodes;

    ExpeditionGame() {
        const auto role = sim.add_device_class(
            [next = std::uint8_t{0}]() mutable { return ExpeditionNode{next++}; },
            schwi::on<Alarm>([](schwi::Context& ctx, ExpeditionNode& node, const Alarm&) {
                node.bind(ctx);
                node.contribute({.kind = 1, .writer = 0, .value = 1});
            }),
            schwi::on<Visit>([](schwi::Context& ctx, ExpeditionNode& node, const Visit& visit) {
                node.bind(ctx);
                require(visit.checkpoint >= 0, "fixture checkpoint cannot be negative");
                node.contribute({.kind = 2, .writer = 0, .value = static_cast<std::uint64_t>(visit.checkpoint)});
            }),
            schwi::on<Collect>([](schwi::Context& ctx, ExpeditionNode& node, const Collect& collect) {
                node.bind(ctx);
                const auto contribution = node.state.supplies.prepare_add(node.writer, collect.amount);
                require(contribution.has_value(), "fixture collection must fit writer's capacity");
                node.contribute({.kind = 3, .writer = contribution->writer, .value = contribution->total});
            }),
            schwi::on<Contribution>([](schwi::Context& ctx, ExpeditionNode& node, const Contribution& retry) {
                node.bind(ctx);
                node.send(retry); // Network retry; never rerun the original collection event.
            }),
            schwi::on<Sync>([](schwi::Context& ctx, ExpeditionNode& node, const Sync&) {
                node.bind(ctx);
                if (node.state.alarm._raised)
                    node.send({.kind = 1, .writer = 0, .value = 1});

                node.send({.kind = 2, .writer = 0, .value = static_cast<std::uint64_t>(node.state.checkpoint._value)});
                for (const auto& entry : node.state.supplies._totals)
                    node.send({.kind = 3, .writer = entry.writer, .value = entry.total});
            }),
            schwi::on<schwi::PacketReceived>(
                [](schwi::Context& ctx, ExpeditionNode& node, const schwi::PacketReceived& event) {
                    if (node.drop_radio) {
                        ++node.dropped;
                        return;
                    }

                    node.bind(ctx);
                    node.transport->handle_radio_receive(event.payload);
                }));
        for (unsigned i = 0; i < 4; ++i) {
            nodes.push_back(sim.add_device(role));
            sim.set_position(nodes.back(), {.x = 5.0 * i, .y = 0.0});
        }
    }

    ExpeditionNode& observed() {
        return sim.state(nodes[3]);
    }

    void run_until(std::chrono::milliseconds time) {
        sim.run_until(schwi::Simulation::TimePoint{time});
    }

    void partition() {
        sim.set_position(nodes[2], {.x = 100.0, .y = 0.0});
        sim.set_position(nodes[3], {.x = 105.0, .y = 0.0});
    }

    void reconnect() {
        sim.set_position(nodes[2], {.x = 10.0, .y = 0.0});
        sim.set_position(nodes[3], {.x = 15.0, .y = 0.0});
    }

    void gossip(std::chrono::milliseconds first, std::chrono::milliseconds last) {
        for (auto time = first; time <= last; time += 20ms)
            for (auto node : nodes)
                sim.at(time, node, Sync{});
    }
};

void alarm_survives_lost_push_and_origin_departure() {
    ExpeditionGame game;
    game.observed().drop_radio = true;
    game.sim.at(1ms, game.nodes[0], Alarm{});
    game.run_until(30ms);
    require(game.sim.state(game.nodes[1]).output.alarm_on, "neighbor must retain the alarm contribution");
    require(game.observed().dropped > 0 && !game.observed().output.alarm_on, "missed push must leave alarm pending");
    game.sim.set_position(game.nodes[0], {.x = -100.0, .y = 0.0});
    game.observed().drop_radio = false;
    game.sim.at(31ms, game.nodes[1], Sync{});
    game.run_until(50ms);
    require(game.observed().output.alarm_on, "relaying must recover the alarm after its origin leaves");
    game.sim.at(51ms, game.nodes[1], Contribution{.kind = 1, .writer = 0, .value = 1});
    game.sim.at(52ms, game.nodes[1], Contribution{.kind = 1, .writer = 0, .value = 0});
    game.run_until(70ms);
    require(game.observed().output.alarm_on, "duplicate or attempted clear must not turn alarm off");
    require(game.observed().rejected == 1, "attempted clear must be rejected");
    require(!game.observed().output.checkpoint_gate_open && !game.observed().output.supply_depot_open,
            "alarm must not establish unrelated game facts");
}

void checkpoint_progress_survives_partition_and_old_updates() {
    ExpeditionGame game;
    game.partition();
    game.sim.at(1ms, game.nodes[0], Visit{.checkpoint = 4});
    game.sim.at(1ms, game.nodes[2], Visit{.checkpoint = 2});
    game.gossip(10ms, 50ms);
    game.run_until(70ms);
    require(game.sim.state(game.nodes[0]).output.checkpoint_gate_open, "checkpoint 4 unlocks locally");
    require(!game.observed().output.checkpoint_gate_open, "remote checkpoint 4 remains unknown during partition");
    game.reconnect();
    game.gossip(71ms, 111ms);
    game.run_until(130ms);
    for (auto node : game.nodes)
        require(game.sim.state(node).output.checkpoint_gate_open, "healing must propagate greatest checkpoint");

    game.sim.at(131ms, game.nodes[0], Contribution{.kind = 2, .writer = 0, .value = 1});
    game.sim.at(132ms, game.nodes[0], Contribution{.kind = 2, .writer = 0, .value = 4});
    game.sim.at(133ms, game.nodes[0], Contribution{.kind = 2, .writer = 0, .value = 99});
    game.run_until(150ms);
    require(game.observed().state.checkpoint.at_least(4) == Observation::Established,
            "old progress must not regress checkpoint");
    require(game.observed().state.checkpoint.at_least(5) == Observation::Pending,
            "invalid progress must not unlock later thresholds");
    require(game.observed().rejected == 1, "out-of-range progress must be rejected");
}

void supply_goal_counts_concurrent_writers_once() {
    ExpeditionGame game;
    game.partition();
    game.sim.at(1ms, game.nodes[0], Collect{.amount = 2});
    game.sim.at(1ms, game.nodes[2], Collect{.amount = 3});
    game.gossip(10ms, 50ms);
    game.run_until(70ms);
    require(!game.observed().output.supply_depot_open, "three known supplies do not meet the goal of six");
    game.reconnect();
    game.gossip(71ms, 111ms);
    game.run_until(130ms);
    require(game.observed().state.supplies.at_least(5) == Observation::Established,
            "concurrent writers must sum to five");
    require(!game.observed().output.supply_depot_open, "duplicate gossip must not turn five supplies into six");
    game.sim.at(131ms, game.nodes[0],
                Contribution{.kind = 3, .writer = game.sim.state(game.nodes[0]).writer, .value = 2});
    game.sim.at(132ms, game.nodes[2],
                Contribution{.kind = 3, .writer = game.sim.state(game.nodes[2]).writer, .value = 1});
    game.run_until(150ms);
    require(!game.observed().output.supply_depot_open, "duplicate and stale totals must not award extra supplies");
    game.sim.at(151ms, game.nodes[1], Collect{.amount = 1});
    game.run_until(170ms);
    require(game.observed().output.supply_depot_open, "a new collection at a third writer must reach six");
    require(game.observed().state.supplies.at_least(7) == Observation::Pending, "goal completion must not overcount");
    require(!game.observed().output.extraction_ready, "supplies alone do not satisfy checkpoint prerequisite");
    game.sim.at(171ms, game.nodes[2], Visit{.checkpoint = 3});
    game.gossip(191ms, 231ms);
    game.run_until(250ms);
    for (auto node : game.nodes) {
        require(game.sim.state(node).output.extraction_ready, "both monotonic prerequisites enable extraction");
        require(game.sim.state(node).state.supplies.at_least(7) == Observation::Pending,
                "repeated gossip must preserve exact goal count");
    }
}

void new_writer_is_discovered_after_partition() {
    ExpeditionGame game;
    // The observed resident has never written and knows no writers. The other group discovers
    // two writers first; the observed resident discovers itself first, while isolated.
    game.sim.set_position(game.nodes[3], {.x = 100.0, .y = 0.0});
    game.sim.at(1ms, game.nodes[0], Collect{.amount = 2});
    game.sim.at(2ms, game.nodes[1], Collect{.amount = 3});
    game.run_until(30ms);
    require(game.observed().state.supplies._totals.empty(), "isolated device has no preallocated writer entries");
    require(game.sim.state(game.nodes[0]).state.supplies._totals.size() == 2,
            "entries must be allocated only for discovered contributors");
    game.sim.at(31ms, game.nodes[3], Collect{.amount = 1});
    game.run_until(50ms);
    require(game.observed().state.supplies._totals.size() == 1, "a new writer can contribute locally during partition");
    require(!game.observed().output.supply_depot_open, "isolated contribution must not imply missing totals");
    game.sim.set_position(game.nodes[3], {.x = 15.0, .y = 0.0});
    game.gossip(51ms, 91ms);
    game.run_until(110ms);
    for (auto node : game.nodes) {
        const auto& counter = game.sim.state(node).state.supplies;
        require(counter._totals.size() == 3, "reconnection must discover the new writer on every replica");
        require(counter._totals == game.observed().state.supplies._totals,
                "different discovery orders must converge by stable identity");
        require(counter.at_least(6) == Observation::Established, "new writer must complete the team goal");
        require(counter.at_least(7) == Observation::Pending, "discovery must not count a writer twice");
    }

    const auto writer = game.observed().writer;
    game.sim.at(111ms, game.nodes[3], Collect{.amount = 1});
    game.sim.at(121ms, game.nodes[3], Contribution{.kind = 3, .writer = writer, .value = 1});
    game.gossip(131ms, 151ms);
    game.run_until(170ms);
    for (auto node : game.nodes) {
        const auto& counter = game.sim.state(node).state.supplies;
        require(counter._totals.size() == 3, "further increments must reuse the same writer entry");
        require(counter.at_least(7) == Observation::Established,
                "second increment must advance the same cumulative total");
        require(counter.at_least(8) == Observation::Pending, "stale retry must not increase the sum");
    }
}

void counter_totals_tolerate_every_delivery_order() {
    std::array<unsigned, 3> order{0, 1, 2};
    const std::array<Contribution, 3> log{{{.kind = 3, .writer = 0, .value = 2},
                                           {.kind = 3, .writer = 0, .value = 5},
                                           {.kind = 3, .writer = 1, .value = 3}}};
    do {
        ExpeditionGame game;
        for (std::size_t i = 0; i < order.size(); ++i)
            game.sim.at(std::chrono::milliseconds{1 + static_cast<int>(i) * 20}, game.nodes[0], log[order[i]]);

        game.run_until(70ms);
        require(game.observed().output.supply_depot_open, "cumulative contributions must unlock regardless of order");
        require(game.observed().state.supplies.at_least(8) == Observation::Established,
                "cumulative total is five plus three");
        require(game.observed().state.supplies.at_least(9) == Observation::Pending,
                "earlier total two must not be added again");
        game.sim.at(71ms, game.nodes[0], Contribution{.kind = 3, .writer = 999999, .value = 101});
        game.sim.at(72ms, game.nodes[0], Contribution{.kind = 3, .writer = 0, .value = 101});
        game.run_until(90ms);
        require(game.observed().rejected == 2, "over-capacity totals from new and existing writers must be rejected");
        require(game.observed().state.supplies.at_least(9) == Observation::Pending,
                "malformed contributions cannot inflate count");
    } while (std::next_permutation(order.begin(), order.end()));
}

} // namespace

int main() {
    alarm_survives_lost_push_and_origin_departure();
    checkpoint_progress_survives_partition_and_old_updates();
    supply_goal_counts_concurrent_writers_once();
    new_writer_is_discovered_after_partition();
    counter_totals_tolerate_every_delivery_order();
    std::cout << "expedition Schwi scenarios passed\n";
}
