#pragma once

// The flag-race test fixture shared with the thesis network experiments.
#include "bricks/tet/node.hpp"
#include "support/recording_hardware.hpp"
#include "support/runtime_packages.hpp"
#include "support/schwi_common.hpp"

#ifdef TET_SCHWI_NS3
#include "bricks/schwi/ns3_radio.hpp"
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <numbers>
#include <optional>
#include <random>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace {

/// Schwi's signal strength as the radio would report it: whole dBm, none if the backend gave none.
std::optional<std::int8_t> dbm(double rssi) {
    if (std::isnan(rssi))
        return std::nullopt;

    return static_cast<std::int8_t>(std::clamp(std::lround(rssi), -128l, 127l));
}

using namespace bricks::tet::test;
namespace tet = bricks::tet;
namespace partial = tet::partial;
using Status = Node::Status;

/// The root is device 0; player devices follow, red first, then blue.
constexpr std::size_t root = 0;

/// The package's LVar slots: the points of each team.
enum : std::uint8_t { Red, Blue };

/// Timeline event types, in name order.
enum : std::uint8_t { Bonus = 1, Won };

std::vector<std::uint8_t> package;

/// A TTL every resident gives flooded messages instead of the one `Airtime::flood` adapts, as a fixed-TTL firmware
/// would; 0 for the adapted one. Joins keep the adapted TTL, so that a device farther than the fixed TTL from the root
/// still joins and the session's traffic is what is compared.
std::uint8_t flood_ttl = 0;

/// Whether fields use ns-3's ESP-NOW MAC and PHY (`area --ns3`) instead of Schwi's 6 m reach.
bool use_ns3 = false;

/// `area --ns3`'s radio: the firmware's field power (20 dBm, its bench line removed) and a path loss fitted to an estimate that
/// boards reliably reach 5-15 m: log-distance with exponent 4.7 and Rayleigh fading. Frames of
/// 150 B then arrive 97 % of the time at 10 m, 91 % at 12 m, 84 % at 15 m, 46 % at 20 m, 7 % at 25 m and never at
/// 30 m. A fit to one sentence, not a measurement of boards.
constexpr double ns3_tx_power_dbm = 20.0, ns3_path_loss_exponent = 4.7, ns3_fading_m = 1.0;

/// The grid step of `area --ns3`: devices beside each other hear 91 % of frames, diagonal ones (17 m) about 70 %,
/// two steps away (24 m) about 10 %.
constexpr double ns3_spacing = 12.0;

/// The seed of a measurement run (`crowd`, `clock`), or none for the tests and `area`, whose figures stay those of
/// their fixed draws. With one, the seed also draws the devices' poll phases and ns-3's session, every device boots at a
/// time of its own in the first second, and Schwi's log and trace are off.
std::optional<std::uint64_t> measurement_seed;
/// Optional test-fixture hooks. Defaults reproduce the historical flag-race tests.
std::function<void(schwi::Config&)> configure_simulation;
bool queue_at_reception = false;
bool fix_join_ttl = false;

schwi::Config simulation_config() {
    using namespace std::chrono_literals;
    schwi::Config config{.radio = {.rssi_from_distance = [](double distance) { return -30.0 - distance; },
                                   .reachability_threshold = -36.0,
                                   .delivery_delay = 2ms},
                         .seed = measurement_seed.value_or(0),
                         // Nothing in a measurement reads Schwi's log or trace, which would hold every reception.
                         .record = measurement_seed ? schwi::Config::Record::Off : schwi::Config::Record::Ram};
#ifdef TET_SCHWI_NS3
    if (use_ns3)
        config.radio_backend_factory = schwi::ns3_radio({.tx_power_dbm = ns3_tx_power_dbm,
                                                         .rng_run = measurement_seed.value_or(1),
                                                         .path_loss_exponent = ns3_path_loss_exponent,
                                                         .fading_m = ns3_fading_m});
#endif
    if (configure_simulation)
        configure_simulation(config);
    return config;
}

constexpr std::uint64_t mac(std::size_t index) {
    return 0x02'00'00'00'00'00ULL + index;
}

struct Act {
    std::function<void(std::uint64_t local_ms)> run;
};

struct Resident {
    std::size_t index;
    std::uint64_t skew;
    std::chrono::milliseconds booted{0};
    std::chrono::milliseconds now{0};
    esp_partition_t journal{16 * 4096};
    bricks::tet::MemoryFileStore library_files{64 * 4096};
    std::mt19937_64 random;
    Air air; ///< What it put on the air, its restarts included.
    std::unique_ptr<MeshNetwork> network;
    std::unique_ptr<Node> node;
    double loss = 0;
    std::map<std::uint8_t, std::size_t> sent; ///< Frames by tag, as Node sent them; what it forwards not counted.
    std::size_t frames = 0;                   ///< All frames Node sent.
    /// Frames received since the last poll, on ns-3's radio, with their signal strength.
    std::vector<std::tuple<tet::DeviceId, std::vector<std::byte>, std::optional<std::int8_t>>> inbox;

    explicit Resident(std::size_t i) : index(i), skew(1000 + 333'333 * i), random(i) {
        boot();
    }

    /// How fast this device's crystal runs against true time, in parts per million (`clock`); 0 elsewhere.
    double ppm = 0;

    std::uint64_t local() const {
        return local_at(now);
    }

    /// The local clock at simulation time `at`.
    std::uint64_t local_at(std::chrono::milliseconds at) const {
        const auto elapsed = static_cast<double>((at - booted).count());
        return static_cast<std::uint64_t>(std::llround(elapsed * (1 + ppm * 1e-6))) + skew;
    }

    void boot() {
        node.reset();
        // On ns-3, as the firmware polls: once per loop pass.
        network = std::make_unique<MeshNetwork>(mac(index), [this] { return local(); }, MeshNetwork::Mesh::Config{},
                                                &air, use_ns3 ? Cadence::Firmware : Cadence::PerFrame);
        node = std::make_unique<Node>(
            Node::Storage{.journal = &journal, .library = &library_files}, mac(index),
            "generic", index == root ? "game" : "player", MeshNetwork::payload_bytes, index == root,
            [this] { return random(); });
        node->send = [this](bricks::disnet::mesh::SendOptions options, std::span<const std::uint8_t> payload) {
            require(payload.size() <= MeshNetwork::payload_bytes, "every packet must fit the transport");
            ++sent[payload[0]];
            ++frames;

            if (flood_ttl && options.kind != bricks::disnet::mesh::Kind::Neighborhood && (fix_join_ttl || payload[0] != tet::JoinFrame::tag))
                options.ttl = flood_ttl;

            return network->send(options, payload);
        };
        node->writable = [this](std::uint8_t priority) { return network->writable(priority); };
        node->air = [this] { return network->air_heard(); };
        network->receive = [this](const bricks::disnet::mesh::Received& message) { node->receive(message); };
    }
};

struct State {
    std::unique_ptr<Resident> resident;
};

/// A partial root and `red + blue` player devices, everyone in reach of everyone until placed otherwise.
struct Field {
    schwi::Simulation sim{simulation_config()};
    std::vector<schwi::TypedDeviceHandle<State>> nodes;
    std::chrono::milliseconds now{0};
    std::size_t count;
    std::size_t reds;
    std::size_t teams;
    std::uint16_t setup = 1;
    std::mt19937_64 random{measurement_seed ? *measurement_seed * 1000 + 17 : 42};
    std::optional<std::size_t> excluded; ///< A device the every-device checks skip.
    std::size_t received = 0;            ///< Frames the radio delivered to any device, before random loss.
    /// When in each 20 ms period a device polls. On Schwi's radio all at its end, as frames never collide; on ns-3's at
    /// a random point fixed per device, as residents' loops are not in step and frames sent at one instant collide.
    /// There a pass runs as the firmware's loop does: the mesh's one poll reads what the radio queue holds and sends
    /// what waits, then the node polls, and what it sends goes out at the next pass (`Cadence::Firmware`).
    std::vector<std::chrono::microseconds> phase;
    /// A measurement's devices boot at a time of their own in the first second (`measurement_seed`): before it, a
    /// device neither polls nor keeps what it hears, so its token bucket and periods don't start in step with the
    /// others'. 0 elsewhere.
    std::vector<std::chrono::milliseconds> boot;

    /// Every device but those in `blank` holds the package. With more than two `teams`, player device i plays team
    /// (i - 1) % teams.
    Field(std::size_t red, std::size_t blue, std::vector<std::size_t> blank = {}, std::size_t teams = 2)
        : count(1 + red + blue), reds(red), teams(teams) {
        const auto type = sim.add_device_class(
            [index = std::size_t{0}]() mutable { return State{.resident = std::make_unique<Resident>(index++)}; },
            schwi::on<Act>([](schwi::Context& ctx, State& state, const Act& act) {
                bind(ctx, *state.resident);
                act.run(state.resident->local());
            }),
            schwi::on<schwi::PacketReceived>(
                [this](schwi::Context& ctx, State& state, const schwi::PacketReceived& event) {
                    bind(ctx, *state.resident);

                    if (now < boot[state.resident->index])
                        return;

                    ++received;

                    if (std::uniform_real_distribution<>(0, 1)(random) < state.resident->loss)
                        return;

                    // On ns-3 like the firmware: a frame waits for the resident's loop, so neighbours that heard one
                    // frame do not all rebroadcast it in the same instant.
                    if (use_ns3 && !queue_at_reception)
                        state.resident->inbox.emplace_back(mac(event.source.value), event.payload, dbm(event.rssi));
                    else
                        state.resident->network->heard(mac(event.source.value), event.payload, dbm(event.rssi));
                }));

        for (std::size_t i = 0; i < count; ++i) {
            nodes.push_back(sim.add_device(type));
            cluster(i);
            phase.push_back(use_ns3 ? std::chrono::microseconds(1 + random() % 20'000) : 20ms);
            boot.push_back(measurement_seed && i != root ? std::chrono::milliseconds(random() % 1000) : 0ms);
        }

        const auto index = tet::decode_package_index(package);
        const auto key =
            std::find_if(index.keys.begin(), index.keys.end(), [](const auto& k) { return k.name == "team"; });
        require(key != index.keys.end(), "flag-race has a team key");
        const auto names =
            std::find_if(index.keys.begin(), index.keys.end(), [](const auto& k) { return k.name == "teamNames"; });
        require(names != index.keys.end() && names->kind == tet::PackageIndex::KeyKind::Names &&
                    teams >= names->min && teams <= names->max,
                "flag-race takes its team names from the setup");
        tet::Setup plan{.number = 1, .name = "race", .game = index.name};
        auto& list = plan.names.emplace_back(tet::Setup::Names{.key = names->key});

        for (std::size_t i = 0; i < teams; ++i)
            list.names.push_back(teams == 2 ? (i == Red ? "red" : "blue") : "team " + std::to_string(i + 1));

        for (std::size_t i = 1; i < count; ++i)
            plan.rows.push_back(
                {.match = tet::Setup::Row::mac_match, .id = mac(i), .values = {{.key = key->key, .value = team(i)}}});

        // Those not blank were prepared near the root: they have the game and the setup.
        for (std::size_t i = 0; i < count; ++i) {
            if (std::find(blank.begin(), blank.end(), i) == blank.end()) {
                node(i).library().put(package);
                node(i).library().put(tet::encode(plan));
            }
        }

        node(root).library().put(tet::encode(plan));
    }

    static void bind(schwi::Context& ctx, Resident& resident) {
        resident.now = std::chrono::duration_cast<std::chrono::milliseconds>(ctx.now().time_since_epoch());
        resident.network->bind(ctx);
    }

    std::uint32_t team(std::size_t i) const {
        if (teams > 2)
            return static_cast<std::uint32_t>((i - 1) % teams);

        return i <= reds ? Red : Blue;
    }

    Resident& resident(std::size_t i) {
        return *sim.state(nodes[i]).resident;
    }

    Node& node(std::size_t i) {
        return *resident(i).node;
    }

    /// Everyone within 5 m of everyone else: in reach (6 m).
    void cluster(std::size_t i) {
        const auto angle = 2 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(count);
        sim.set_position(nodes[i], {.x = 2.4 * std::cos(angle), .y = 2.4 * std::sin(angle)});
    }

    void place(std::size_t i, double x, double y = 0.0) {
        sim.set_position(nodes[i], {.x = x, .y = y});
    }

    void away(std::size_t i) {
        place(i, 1000.0 * static_cast<double>(i + 1));
    }

    void set_loss(double loss) {
        for (std::size_t i = 0; i < count; ++i)
            resident(i).loss = loss;
    }

    void act(std::size_t i, std::function<void(Node&, std::uint64_t)> action) {
        now += 5ms;
        sim.at(now, nodes[i], Act{.run = [this, i, action](std::uint64_t local) { action(node(i), local); }});
        sim.run_until(schwi::Simulation::TimePoint{now});
    }

    void pass(std::chrono::milliseconds duration) {
        for (const auto end = now + duration; now < end; now += 20ms) {
            for (std::size_t i = 0; i < count; ++i)
                sim.at(schwi::Simulation::TimePoint{now + phase[i]}, nodes[i],
                       Act{.run = [this, i](std::uint64_t local) {
                           if (now < boot[i]) {
                               resident(i).inbox.clear();
                               return;
                           }

                           for (const auto& [from, frame, rssi] : std::exchange(resident(i).inbox, {}))
                               resident(i).network->heard(from, frame, rssi);

                           if (use_ns3) {
                               resident(i).network->poll();
                               node(i).poll(local);
                           } else {
                               node(i).poll(local);
                               resident(i).network->poll();
                           }
                       }});

            sim.run_until(schwi::Simulation::TimePoint{now + 20ms});
        }
    }

    /// Passes time 100 ms at a time until `done`, for at most `limit`; how long it took, or nothing.
    std::optional<std::chrono::milliseconds> settle(const std::function<bool()>& done,
                                                    std::chrono::milliseconds limit = 120'000ms) {
        const auto from = now;

        while (!done()) {
            if (now - from >= limit)
                return std::nullopt;

            pass(100ms);
        }

        return now - from;
    }

    void create() {
        act(root, [this](Node& n, std::uint64_t local) { n.create_session(setup, local); });
        pass(3000ms);
    }

    void start() {
        act(root, [](Node& n, std::uint64_t local) { n.start(local); });
        pass(1000ms);
    }

    void pause() {
        act(root, [](Node& n, std::uint64_t local) { n.pause(local); });
        pass(1000ms);
    }

    /// A press on the resident's hardware; whether it became an event.
    template <typename Event> bool press(std::size_t i) {
        const auto before = node(i)._events;
        act(i, [](Node& n, std::uint64_t) { n.hardware().post<Event>(); });
        return node(i)._events == before + 1;
    }

    /// The organizer's award button on the root; whether its root event applied.
    bool award(std::uint8_t team) {
        bool applied = false;
        act(root,
            [&](Node& n, std::uint64_t local) { applied = n.input(team == Red ? "award-red" : "award-blue", local); });
        return applied;
    }

    std::optional<std::string> shown(std::size_t i) {
        act(i, [](Node& n, std::uint64_t local) { n.tick(local); });
        return node(i).hardware()._shown;
    }

    const tet::test::Node::PartialSession& run(std::size_t i) {
        const auto* out = node(i).partial();
        require(out != nullptr, "a partial-root session is loaded");
        return *out;
    }

    const partial::RootPlay& referee() {
        return *run(root).root();
    }

    std::uint32_t timeline_events(std::size_t i) {
        return i == root ? referee().timeline_events() : run(i).local()->timeline_events();
    }

    /// LVar slot `slot` as device `i` reads it.
    std::uint32_t lvar(std::size_t i, std::uint8_t slot) {
        return i == root ? referee().lvar(slot) : run(i).carrier()->lvars().value(slot);
    }

    /// Whether every device reads at least `value` in `slot`.
    bool every_device_reads(std::uint8_t slot, std::uint32_t value) {
        for (std::size_t i = 0; i < count; ++i) {
            if (i != excluded && (node(i).status() != Status::Loaded || lvar(i, slot) < value))
                return false;
        }

        return true;
    }

    /// Whether every device has applied at least `number` timeline events.
    bool every_device_applied(std::uint32_t number) {
        for (std::size_t i = 1; i < count; ++i) {
            if (i != excluded && (node(i).status() != Status::Loaded || timeline_events(i) < number))
                return false;
        }

        return true;
    }

    /// The timeline event numbers of resident `i`'s `L` records, in journal order.
    std::vector<std::uint32_t> applied(std::size_t i) {
        std::vector<std::uint32_t> out;
        node(i).device().journal().records([&](const auto&, std::span<const std::uint8_t> bytes, std::size_t) {
            if (bytes[0] == partial::LocalRecords::timeline_event_kind)
                out.push_back(partial::LocalRecords::timeline_event(bytes, *node(i).game()).number);

            return true;
        });
        return out;
    }

    /// The root's records, in journal order.
    std::vector<partial::RootRecord> records() {
        std::vector<partial::RootRecord> out;
        node(root).device().journal().records([&](const auto&, std::span<const std::uint8_t> bytes, std::size_t) {
            if (partial::RootRecord::is(bytes))
                out.push_back(partial::RootRecord::decode(bytes, *node(root).game()));

            return true;
        });
        return out;
    }

    void restart(std::size_t i) {
        act(i, [this, i](Node&, std::uint64_t) {
            resident(i).booted = resident(i).now;
            resident(i).skew = 0;
            resident(i).boot();
        });
    }

    /// Every player device picks the flag, waits for the beacons, then scores `scores` times.
    void pick_and_score(std::size_t scores) {
        for (std::size_t i = 1; i < count; ++i)
            require(press<Pick>(i), "a pick is an event");

        pass(6000ms);

        for (std::size_t round = 0; round < scores; ++round) {
            for (std::size_t i = 1; i < count; ++i)
                require(press<Score>(i), "a score next to a carrier is an event");

            pass(200ms);
        }
    }
};

} // namespace
