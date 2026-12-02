#pragma once

#include "bricks/tet/lvar/finite_set.hpp"
#include "schwi_common.hpp"

#include <array>
#include <memory>
#include <algorithm>

namespace bricks::tet::test {

struct Press {};
struct Gossip {};
struct SendPayload {
    std::vector<std::uint8_t> bytes;
};

// Test-only execution/replication driver. Uses production FiniteSet and Flood,
// plus the existing Disnet Schwi transport. The two packet tags below are a
// fixture protocol, not Tet's eventual wire format or durable modification log.
struct Node {
    std::size_t button;
    FiniteSet pressed;
    std::vector<std::size_t> all;
    std::unique_ptr<SchwiTransport> transport;
    std::unique_ptr<Router> router;
    bool unlocked = false;
    std::size_t unlock_transitions = 0;
    std::size_t duplicates = 0;
    std::size_t rejected = 0;
    std::size_t dropped_radio_packets = 0;
    bool drop_radio = false;

    Node(std::uint8_t address, std::size_t count, std::size_t button_member, const std::vector<std::size_t>& required)
        : button(button_member), pressed(count), all(required),
          transport(std::make_unique<SchwiTransport>(SchwiAddress{.value = address})),
          router(std::make_unique<Router>(*transport)) {}

    void render() {
        const auto observation = pressed.contains_all(all);
        require(observation != Observation::Invalid, "valid definition must yield a valid threshold");
        const bool next = observation == Observation::Established;
        require(!unlocked || next, "an established door threshold must never become pending");
        if (!unlocked && next)
            ++unlock_transitions;

        unlocked = next;
    }

    void receive(const Packet& packet) {
        const auto& bytes = packet.payload;
        Change result = Change::Invalid;
        if (bytes.size() == 2 && bytes[0] == 1) {
            result = pressed.include(bytes[1]);
        } else if (bytes.size() == pressed._bits.size() + 1 && bytes[0] == 2) {
            FiniteSet snapshot{pressed._member_count};
            std::copy(bytes.begin() + 1, bytes.end(), snapshot._bits.begin());
            result = pressed.merge(snapshot);
        }

        rejected += result == Change::Invalid;
        duplicates += result == Change::Unchanged;
        render();
    }

    // Install callbacks after Schwi has moved the factory result into storage.
    // Each event binds the current simulation context before any radio work.
    void bind(schwi::Context& ctx) {
        transport->bind(ctx);
        transport->register_callback([this](Packet packet) { router->handle_packet(packet); });
        router->register_callback([this](Packet packet) { receive(packet); });
    }

    void send(std::vector<std::uint8_t> bytes) {
        router->send({.source = {},
                      .target = SchwiTransport::broadcast_address(),
                      .source_seq = 0,
                      .payload = std::move(bytes)});
    }
};

struct Game {
    schwi::Simulation sim{{.radio = {
                               .rssi_from_distance = [](double distance) { return -30.0 - distance; },
                               .reachability_threshold = -36.0,
                               .delivery_delay = 2ms,
                           }}};
    std::vector<schwi::TypedDeviceHandle<Node>> nodes;

    explicit Game(std::size_t count = 3, std::array<std::size_t, 3> members = {0, 1, 2}) {
        require(count > 0 && count <= 256, "fixture include encoding uses one-byte member indices");
        for (auto member : members)
            require(member < count, "fixture button must belong to runtime universe");

        const std::vector<std::size_t> required(members.begin(), members.end());
        auto device_class = sim.add_device_class(
            [count, members, required, next = std::uint8_t{0}]() mutable {
                const auto index = next++;
                return Node{static_cast<std::uint8_t>(index + 1), count, index < 3 ? members[index] : count, required};
            },
            schwi::on<Press>([](schwi::Context& ctx, Node& node, const Press&) {
                node.bind(ctx);
                require(node.pressed.include(node.button) != Change::Invalid, "invalid local button binding");
                node.render();
                node.send({1, static_cast<std::uint8_t>(node.button)});
            }),
            schwi::on<Gossip>([](schwi::Context& ctx, Node& node, const Gossip&) {
                node.bind(ctx);
                std::vector<std::uint8_t> bytes{2};
                bytes.insert(bytes.end(), node.pressed._bits.begin(), node.pressed._bits.end());
                node.send(std::move(bytes));
            }),
            schwi::on<SendPayload>([](schwi::Context& ctx, Node& node, const SendPayload& event) {
                node.bind(ctx);
                node.send(event.bytes);
            }),
            schwi::on<schwi::PacketReceived>([](schwi::Context& ctx, Node& node, const schwi::PacketReceived& event) {
                if (node.drop_radio) {
                    ++node.dropped_radio_packets;
                    return;
                }

                node.bind(ctx);
                node.transport->handle_radio_receive(event.payload);
            }));
        for (std::size_t i = 0; i < 4; ++i) {
            nodes.push_back(sim.add_device(device_class));
            sim.set_position(nodes.back(), {.x = static_cast<double>(i) * 5.0, .y = 0.0});
        }
    }

    void run_until(std::chrono::milliseconds time) {
        sim.run_until(schwi::Simulation::TimePoint{time});
    }

    Node& door() {
        return sim.state(nodes[3]);
    }

    void require_converged() {
        for (const auto node : nodes)
            require(sim.state(node).pressed.contains_all(sim.state(node).all) == Observation::Established,
                    "every replica must establish all three presses");

        require(door().unlocked, "door output must be unlocked after convergence");
    }

    void gossip_between(std::chrono::milliseconds start, std::chrono::milliseconds end) {
        for (auto time = start; time <= end; time += 20ms)
            for (const auto node : nodes)
                sim.at(time, node, Gossip{});
    }
};

} // namespace bricks::tet::test
