#pragma once

#include "bricks/tet/node.hpp"
#include "schwi_common.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace bricks::tet::test {

/// One board of a field: a station standing at a place, or a board carried by a player.
struct BoardSpec {
    const char* hardware;
    std::string class_name; ///< Empty for an unassigned board.
    std::vector<std::pair<std::string, std::string>> choices;
    std::size_t place = 0;
    bool carried = false;
};

/**
 * @brief Boards on a field too large for the radio, linked only by walking players.
 *
 * Every board is a complete Node over simulated flash, with a drifting clock and a lossy radio.
 * Board 0 is the root. Movement, loss and all other randomness follow from one seed.
 */
struct WalkingField {
    struct Poll {};
    struct Act {
        std::function<void()> run;
    };

    struct Board {
        std::size_t index;
        const BoardSpec& spec;
        std::mt19937_64 random;
        double rate; ///< How fast this board's crystal runs.
        std::chrono::milliseconds booted{0}, now{0};
        std::uint64_t skew;
        esp_partition_t control{8 * 4096}, journal{64 * 4096}, first{16 * 4096}, second{16 * 4096};
        SchwiTransport transport;
        std::unique_ptr<Router> router;
        std::unique_ptr<Node> node;

        Board(std::size_t i, const BoardSpec& s, std::mt19937_64 engine)
            : index(i), spec(s), random(engine), rate(1.0 + (static_cast<double>(random() % 41) - 20.0) * 1e-6),
              skew(random() % 1'000'000), transport(SchwiAddress{.value = static_cast<std::uint8_t>(i + 1)}) {
            boot();
            transport.register_callback([this](Packet packet) { router->handle_packet(packet); });
        }

        std::uint64_t local() const {
            return static_cast<std::uint64_t>(static_cast<double>((now - booted).count()) * rate) + skew;
        }

        void boot() {
            node.reset();
            router = std::make_unique<Router>(transport, Router::Config{.ttl = Device::push_ttl});
            node = std::make_unique<Node>(
                Node::Storage{
                    .control = &control, .journal = &journal, .first_library = &first, .second_library = &second},
                mac(index), spec.hardware, Router::max_payload_size, index == 0, [this] { return random(); });
            node->send = [this](const auto& bytes) { router->send(packet(bytes)); };
            node->send_nearby = [this](const auto& bytes) { router->send(packet(bytes), 0); };
            router->register_callback([this](Packet received) { node->receive(received.payload, local()); });
        }

        /// A restart loses the local clock.
        void restart() {
            booted = now;
            skew = 0;
            boot();
        }

        static Packet packet(const std::vector<std::uint8_t>& bytes) {
            return {.source = {}, .target = SchwiTransport::broadcast_address(), .source_seq = 0, .payload = bytes};
        }
    };

    struct State {
        std::unique_ptr<Board> board;
    };

    static constexpr double radio_range = 25.0;
    static constexpr auto poll_period = std::chrono::milliseconds{200};

    std::vector<BoardSpec> specs;
    std::vector<schwi::Position> places;
    schwi::Simulation sim;
    std::mt19937_64 random;
    double loss;
    std::vector<schwi::TypedDeviceHandle<State>> nodes;
    std::vector<schwi::MovementHandle> walks;
    std::chrono::milliseconds now{0};
    double worst_clock = 0;

    std::function<void(std::size_t player, std::size_t place)> arrived; ///< A player reached a place.
    std::function<std::vector<double>(std::size_t player)> choose;      ///< Weights of all places, per decision.
    std::function<void(Board&)> checked;                                ///< Called after every poll.

    WalkingField(std::uint64_t seed, double packet_loss, std::vector<BoardSpec> boards,
                 std::vector<schwi::Position> positions)
        : specs(std::move(boards)), places(std::move(positions)),
          sim({.radio = {.rssi_from_distance = [](double distance) { return -distance; },
                         .reachability_threshold = -radio_range,
                         .delivery_delay = std::chrono::milliseconds{2}},
               .seed = seed}),
          random(sim.make_random_engine()), loss(packet_loss) {
        const auto type = sim.add_device_class(
            [this, index = std::size_t{0}]() mutable {
                const auto i = index++;
                return State{.board = std::make_unique<Board>(i, specs[i], sim.make_random_engine())};
            },
            schwi::on<Poll>([this](schwi::Context& ctx, State& state, const Poll&) {
                bind(ctx, *state.board);
                state.board->node->poll(state.board->local());
                check_clock(*state.board);

                if (checked)
                    checked(*state.board);
            }),
            schwi::on<Act>([](schwi::Context& ctx, State& state, const Act& act) {
                bind(ctx, *state.board);
                act.run();
            }),
            schwi::on<schwi::ObjectiveReached>(
                [this](schwi::Context&, State& state, const schwi::ObjectiveReached& event) {
                    if (arrived)
                        arrived(state.board->index, event.objective);
                }),
            schwi::on<schwi::PacketReceived>(
                [this](schwi::Context& ctx, State& state, const schwi::PacketReceived& event) {
                    bind(ctx, *state.board);

                    if (std::uniform_real_distribution<>(0, 1)(random) >= loss)
                        state.board->transport.handle_radio_receive(event.payload);
                }));

        for (const auto& spec : specs) {
            nodes.push_back(sim.add_device(type));
            sim.set_position(nodes.back(), places[spec.place]);
        }

        for (std::size_t i = 0; i < places.size(); ++i) {
            for (std::size_t j = 0; j < i; ++j)
                require(distance(i, j) > 2 * radio_range, "places must not hear each other");
        }
    }

    static std::uint64_t mac(std::size_t index) {
        return 0x02'00'00'00'00'00ULL + index;
    }

    static void bind(schwi::Context& ctx, Board& board) {
        board.now = std::chrono::duration_cast<std::chrono::milliseconds>(ctx.now().time_since_epoch());
        board.transport.bind(ctx);
    }

    std::size_t size() const {
        return specs.size();
    }

    Board& board(std::size_t i) {
        return *sim.state(nodes[i]).board;
    }

    Node& node(std::size_t i) {
        return *board(i).node;
    }

    double distance(std::size_t i, std::size_t j) const {
        return std::hypot(places[i].x - places[j].x, places[i].y - places[j].y);
    }

    /// Everything a setup needs to know about this field.
    Setup setup(std::string name, std::uint32_t revision, std::string game) const {
        Setup out{.name = std::move(name), .revision = revision, .game = std::move(game), .entries = {}};

        for (std::size_t i = 0; i < specs.size(); ++i) {
            if (!specs[i].class_name.empty())
                out.entries.push_back({.mac = mac(i), .class_name = specs[i].class_name, .choices = specs[i].choices});
        }

        return out;
    }

    /// Players walk between places. After each stop, `choose` decides where they tend to go next.
    void walk(std::chrono::minutes duration) {
        for (std::size_t i = 0; i < specs.size(); ++i) {
            if (!specs[i].carried)
                continue;

            schwi::ObjectiveMovement movement{.objectives = {},
                                              .initial_objective = specs[i].place,
                                              .speed = {.min = 1.5, .max = 3.0},
                                              .update_interval = std::chrono::milliseconds{500},
                                              .strategy = {}};

            for (const auto& place : places)
                movement.objectives.push_back(
                    {.position = place, .dwell_seconds = {.min = 5, .max = 15}, .transitions = {}});

            movement.strategy = [this, i](const schwi::Simulation&, schwi::DeviceHandle, std::size_t here,
                                          std::span<const schwi::ObjectiveTransition>) {
                const auto weights = choose(i);
                std::vector<schwi::ObjectiveTransition> out;

                for (std::size_t place = 0; place < weights.size(); ++place)
                    out.push_back({.target = place, .weight = place == here ? 0.0 : weights[place]});

                return out;
            };
            walks.push_back(schwi::start_objective_movement(sim, nodes[i], movement, duration));
        }
    }

    /// Let something happen at a board after a delay, unless the simulation ends before.
    void later(std::size_t i, std::chrono::milliseconds delay, std::function<void(Node&, std::uint64_t)> action) {
        sim.after(delay, nodes[i], Act{.run = [this, i, action] { action(node(i), board(i).local()); }});
    }

    void act(std::size_t i, std::function<void(Node&, std::uint64_t)> action) {
        now += std::chrono::milliseconds{1};
        sim.at(now, nodes[i], Act{.run = [this, i, action] { action(node(i), board(i).local()); }});
        sim.run_until(schwi::Simulation::TimePoint{now});
    }

    void pass(std::chrono::milliseconds duration) {
        for (const auto end = now + duration; now < end;) {
            now += poll_period;

            for (const auto node : nodes)
                sim.at(now, node, Poll{});

            sim.run_until(schwi::Simulation::TimePoint{now});
        }
    }

    void restart(std::size_t i) {
        act(i, [this, i](Node&, std::uint64_t) { board(i).restart(); });
    }

    std::size_t count(const std::function<bool(Node&)>& condition) {
        std::size_t out = 0;

        for (std::size_t i = 0; i < specs.size(); ++i)
            out += condition(node(i));

        return out;
    }

    /// Everyone meets.
    void gather() {
        for (auto& walk : walks)
            walk.stop();

        walks.clear();

        for (std::size_t i = 0; i < specs.size(); ++i)
            sim.set_position(nodes[i], {.x = places[0].x + 0.3 * static_cast<double>(i), .y = places[0].y});
    }

    /// Everyone returns to where they belong.
    void scatter() {
        for (std::size_t i = 0; i < specs.size(); ++i)
            sim.set_position(nodes[i], places[specs[i].place]);
    }

    /// Clocks may drift by a second.
    void check_clock(Board& b) {
        const auto& clock = b.node->device().clock();
        auto& root = board(0);

        if (!clock._synchronized || !root.node->device().clock()._synchronized)
            return;

        root.now = b.now;
        const auto difference = std::abs(static_cast<double>(clock.now(b.local())) -
                                         static_cast<double>(root.node->device().clock().now(root.local())));
        worst_clock = std::max(worst_clock, difference);
        require(difference <= GameClock::tolerance_ms, "clocks must agree within a second");
    }
};

} // namespace bricks::tet::test
