// The flag-race example (ts/games/flag-race; docs/architecture.md) through Node over the Schwi
// radio: a referee on a partial root and red and blue player devices. `scenarios` plays six residents: two claims at
// once give one `won`, a resident away for ten timeline events catches up in order, a root restart applies retried
// requests once, LVars converge along a four-hop line at 20 % loss, and a pause refuses input but keeps earlier events.
// `congestion` plays twenty residents in range at 30 % loss while one of them downloads the package, and prints what it
// measured. `area` plays fifty devices on a grid 11 hops across, once per Flood TTL given or with the adapted one
// (`adapted`), and prints by hop what arrived and when; `area --ns3` does so on ns-3's ESP-NOW MAC and PHY, with
// collisions, in a build with SCHWI_WITH_NS3=ON. `crowd` and `clock` are measurements for shared values
// (docs/full-root.md): 50 or 100 devices playing in one collision domain,
// and the session clock's skew under crystal drift across partitions.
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
    esp_partition_t journal{16 * 4096}, first{32 * 4096}, second{32 * 4096};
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
            Node::Storage{.journal = &journal, .first_library = &first, .second_library = &second}, mac(index),
            "generic", index == root ? "game" : "player", MeshNetwork::payload_bytes, index == root,
            [this] { return random(); });
        node->send = [this](bricks::disnet::mesh::SendOptions options, std::span<const std::uint8_t> payload) {
            require(payload.size() <= MeshNetwork::payload_bytes, "every packet must fit the transport");
            ++sent[payload[0]];
            ++frames;

            if (flood_ttl && options.kind != bricks::disnet::mesh::Kind::Neighborhood && payload[0] != tet::JoinFrame::tag)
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
                    if (use_ns3)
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

/// 1..n.
std::vector<std::uint32_t> numbers(std::uint32_t n) {
    std::vector<std::uint32_t> out;

    for (std::uint32_t i = 1; i <= n; ++i)
        out.push_back(i);

    return out;
}

/**
 * Six residents and the root in reach. A red and a blue player device claim in the same instant: the first to arrive
 * wins, the other is applied with a false guard, and every device applies the one `won` once. Then a resident away for
 * ten of the organizer's awards catches up on all of them in order.
 */
void one_winner_and_catching_up() {
    Field field(3, 3);
    field.create();
    field.start();
    field.pick_and_score(4);
    require(field.settle([&] { return field.every_device_reads(Red, 12) && field.every_device_reads(Blue, 12); })
                .has_value(),
            "both teams' 12 points reach every device");

    // Two claims at the same instant, by red player device 1 and blue player device 4.
    const auto events = field.node(1)._events;
    require(field.node(4)._events == events, "both made the same events so far");
    field.now += 5ms;

    for (const std::size_t i : {1, 4})
        field.sim.at(field.now, field.nodes[i],
                     Act{.run = [&field, i](std::uint64_t) { field.node(i).hardware().post<Claim>(); }});

    field.sim.run_until(schwi::Simulation::TimePoint{field.now});
    require(field.node(1)._events == events + 1 && field.node(4)._events == events + 1, "both claims are events");
    require(field.settle([&] { return field.every_device_applied(1); }).has_value(),
            "every device applies a timeline event");
    field.pass(5000ms);

    const auto records = field.records();
    require(records.size() == 2, "the root journaled both claims");
    require(records[0].applied && records[0].emitted && records[0].emitted->type == Won, "the first won");
    require(!records[1].applied && !records[1].emitted, "the second was consumed with a false guard");
    const auto winner = records[0].emitted->data.at(0);
    require(records[0].owner == mac(winner == Red ? 1 : 4), "the winner is the team of the claim that came first");
    require(field.referee().timeline_events() == 1 && field.shown(root) == "open=0 awards=0", "exactly one won");

    for (std::size_t i = 1; i < field.count; ++i) {
        require(field.applied(i) == numbers(1), "every device applied it once");
        require(field.shown(i)->starts_with("finished=1 winner=" + std::to_string(winner)), "and reacted");
        require(field.run(i).outbox().requests().empty(), "nothing is left unacknowledged");
    }

    // Resident 6 walks away; the organizer awards ten times.
    field.away(6);
    field.pass(1000ms);

    for (std::uint8_t i = 0; i < 10; ++i) {
        require(field.award(i % 2 == 0 ? Red : Blue), "an award is a root event");
        field.pass(1000ms);
    }

    require(field
                .settle([&] {
                    for (std::size_t i = 1; i < 6; ++i) {
                        if (field.timeline_events(i) != 11)
                            return false;
                    }

                    return true;
                })
                .has_value(),
            "the residents in reach apply every award");
    require(field.timeline_events(6) == 1, "resident 6, away, applied none");

    field.cluster(6);
    const auto caught = field.settle([&] { return field.timeline_events(6) == 11; });
    require(caught.has_value(), "resident 6 catches up once back");
    require(field.applied(6) == numbers(11), "in order, each once");
    // The award pushes the count of awards before it (atomic events), so the tenth bonus carries 9.
    require(field.shown(6) == "finished=1 winner=" + std::to_string(winner) + " bonuses=10 last=9",
            "its reactions saw every award");

    for (std::size_t i = 0; i < field.count; ++i)
        require(field.node(i).error() == std::nullopt, "nobody failed");

    std::cout << "one winner of two claims at once; resident 6 caught up on 10 timeline events in "
              << caught->count() / 1000.0 << " s from the register's timeline\n";
}

/**
 * Every resident claims twice and the root restarts 20 ms later, before it acknowledges what it has journaled:
 * residents retry, and the restarted root applies each request once, acknowledging the ones it had already applied.
 */
/// The same package with eight teams the setup names: each team's points are its own, on every device.
void eight_teams() {
    Field field(8, 0, {}, 8);
    field.create();
    field.start();
    field.pick_and_score(3);

    for (std::uint8_t team = 0; team < 8; ++team) {
        require(field.settle([&] { return field.every_device_reads(team, 3); }).has_value(),
                "each team's 3 points reach every device");
    }

    require(field.lvar(root, 0) == 3 && field.lvar(root, 7) == 3, "and no team has another's");
}

void root_restart_applies_retries_once() {
    Field field(3, 3);
    field.create();
    field.start();
    field.pick_and_score(4);
    require(field.settle([&] { return field.every_device_reads(Red, 12) && field.every_device_reads(Blue, 12); })
                .has_value(),
            "the points reach every device");

    for (int round = 0; round < 2; ++round) {
        for (std::size_t i = 1; i < field.count; ++i)
            require(field.press<Claim>(i), "a claim is an event");
    }

    // The root journals a request when it receives it and acknowledges at its next poll: restart it in between.
    const auto acks = field.resident(root).sent[0xc2];

    const auto requested = [&] {
        std::size_t out = 0;

        for (std::size_t i = 1; i < field.count; ++i)
            out += field.resident(i).sent[0xc1];

        return out;
    };

    for (auto waited = 0ms; requested() == 0 && waited < 5000ms; waited += 20ms)
        field.pass(20ms);

    // Polls are 20 ms apart and delivery takes 2: step a millisecond at a time to between the two.
    for (int step = 0; step < 10 && field.records().empty(); ++step) {
        field.now += 1ms;
        field.sim.run_until(schwi::Simulation::TimePoint{field.now});
    }

    const auto before = field.records().size();
    const auto first_frames = requested();
    require(before > 0 && field.resident(root).sent[0xc2] == acks,
            "the root journaled requests it has not acknowledged");
    field.restart(root);
    field.pass(5000ms);
    require(field.node(root).status() == Status::Loaded, "the root loads again");
    require(field.referee().replayed() == before, "from the records it had journaled");

    const auto drained = field.settle([&] {
        for (std::size_t i = 1; i < field.count; ++i) {
            if (!field.run(i).outbox().requests().empty())
                return false;
        }

        return true;
    });
    require(drained.has_value(), "every request is acknowledged in the end");

    std::map<std::uint64_t, std::vector<std::uint32_t>> sequences;

    for (const auto& record : field.records())
        sequences[record.owner].push_back(record.sequence);

    std::size_t frames = 0;

    for (std::size_t i = 1; i < field.count; ++i) {
        require(sequences[mac(i)] == std::vector<std::uint32_t>{1, 2}, "each request journaled once, in order");
        require(field.referee().applied(mac(i)) == 2, "and applied once");
        frames += field.resident(i).sent[0xc1];
    }

    require(frames > first_frames, "the residents sent their requests again");
    require(field.referee().timeline_events() == 1, "one won");
    require(field.settle([&] { return field.every_device_applied(1); }).has_value(), "which every device applies");
    std::cout << "root restart: " << before << " of 12 requests journaled before it in " << first_frames
              << " request frames, " << frames << " request frames in all, every request applied once\n";
}

/**
 * Root and four player devices in a line, each hearing only its neighbours, 20 % of frames lost: every point scored
 * reaches the far end, four hops from the root, and the root.
 */
void lvars_along_a_line() {
    Field field(3, 3);

    for (std::size_t i = 0; i <= 4; ++i)
        field.place(i, 5.0 * static_cast<double>(i));

    field.away(5);
    field.away(6);
    field.set_loss(0.2);
    field.create();
    field.start();
    // The start travels the line by Flood (two hops) and by each resident's register Trickle beyond.
    require(field
                .settle([&] {
                    for (std::size_t i = 1; i <= 4; ++i) {
                        if (field.node(i).status() != Status::Loaded || !field.node(i).device().active())
                            return false;
                    }

                    return true;
                })
                .has_value(),
            "the whole line plays");

    for (std::size_t i = 1; i <= 4; ++i)
        require(field.press<Pick>(i), "a pick");

    // Until every resident heard each neighbor's latest beacon.
    require(field
                .settle(
                    [&] {
                        for (std::size_t i = 1; i <= 4; ++i) {
                            const auto& heard = field.node(i).partial()->carrier()->neighborhood();

                            for (std::size_t j = 1; j <= 4; ++j) {
                                const auto* neighbor = heard.find(mac(j));

                                if (j != i && neighbor &&
                                    !std::ranges::equal(heard.beacon(*neighbor),
                                                        field.node(j).partial()->carrier()->beacon()))
                                    return false;
                            }
                        }

                        return true;
                    },
                    30'000ms)
                .has_value(),
            "every beacon heard");

    for (int round = 0; round < 3; ++round) {
        for (std::size_t i = 1; i <= 4; ++i)
            require(field.press<Score>(i), "a score next to a carrier");

        field.pass(500ms);
    }

    // Red: player devices 1–3, three scores each; blue: player device 4.
    const auto line = [&] {
        for (std::size_t i = 0; i <= 4; ++i) {
            if (field.lvar(i, Red) != 9 || field.lvar(i, Blue) != 3)
                return false;
        }

        return true;
    };
    const auto took = field.settle(line, 120'000ms);
    require(took.has_value(), "every device on the line reads every point");
    std::cout << "LVars along a 4-hop line at 20 % loss: converged " << took->count() / 1000.0
              << " s after the last score\n";
}

/**
 * A pause refuses input on the residents that heard it and keeps what came before it, including an event a resident
 * made away from the root before it heard of the pause.
 */
void pause_keeps_earlier_events() {
    Field field(3, 3);
    field.create();
    field.start();
    field.pick_and_score(4);
    require(field.settle([&] { return field.every_device_reads(Red, 12); }).has_value(), "red's points converge");

    field.away(5);
    field.pass(1000ms);
    field.pause();
    require(!field.press<Score>(2) && !field.press<Pick>(2), "a resident that heard the pause refuses input");
    require(field.press<Claim>(5), "resident 5, away, has not heard it and claims");
    const auto sequence = field.run(2).local()->sequence();

    field.cluster(5);
    require(field.settle([&] { return !field.node(5).device().active(); }).has_value(), "resident 5 hears the pause");
    require(!field.press<Score>(5), "and then refuses input too");
    require(field.settle([&] { return field.run(5).outbox().requests().empty(); }).has_value(),
            "its claim from before is sent and acknowledged while paused");
    require(field.referee().applied(mac(5)) == 1 && field.referee().timeline_events() == 1,
            "the root applied it: won");
    require(field.settle([&] { return field.every_device_applied(1); }).has_value(),
            "and every device applies the timeline event while paused");
    // The timeline event's `L` record took the one number since.
    require(field.run(2).local()->sequence() == sequence + 1 && field.every_device_reads(Red, 12),
            "earlier events are kept: sequences and points unchanged");

    field.start();
    require(field.press<Pick>(2), "input again after the start");
    require(field.shown(2) == "finished=1 winner=1 bonuses=0 last=0", "with the state from before the pause");
}

/**
 * Twenty residents and the root in reach, 30 % of frames lost. Nineteen play for three minutes: scores for the first
 * half, then claims (requests), and an organizer award every 10 s. Resident 20 arrives after 20 s without the package
 * and downloads it from the others while they play. Measures frames per device per second, how long timeline events and
 * LVar values take to reach every playing device, and the download.
 */
void congestion() {
    constexpr std::size_t residents = 20;
    // The package padded to nearly the largest object, so that the download takes as long as a large game's.
    package = tet::test::package_variant(package, {.name = "flag-race-padded", .revision = 1, .padding = 22'000});
    Field field(residents / 2, residents / 2, {residents});
    // Resident 20 cannot play until it holds the package: the probes wait only for the others.
    field.excluded = residents;
    field.away(residents);
    field.set_loss(0.3);
    field.create();
    field.start();
    require(field
                .settle([&] {
                    for (std::size_t i = 1; i < residents; ++i) {
                        if (field.node(i).status() != Status::Loaded || !field.node(i).device().active())
                            return false;
                    }

                    return true;
                })
                .has_value(),
            "the residents holding the package play");

    for (std::size_t i = 1; i < residents; ++i)
        require(field.press<Pick>(i), "a pick");

    field.pass(6000ms);

    /// When something happened, and what every device must hold for it to have arrived.
    struct Probe {
        std::chrono::milliseconds at;
        bool timeline_event; ///< A timeline event number every device must have applied, else an LVar value every
                             ///< device must read.
        std::uint8_t slot;
        std::uint32_t value;
    };

    std::vector<Probe> probes;
    std::vector<double> event_ms, lvar_ms;
    std::vector<std::size_t> frames(field.count, 0);  ///< Frames sent before the second being measured.
    std::vector<std::size_t> busiest(field.count, 0); ///< Most frames sent in one second, per device.
    std::optional<std::chrono::milliseconds> arrived, downloaded;
    std::size_t scores = 0, claims = 0, awards = 0;
    std::mt19937_64 random{7};
    std::uniform_int_distribution<std::size_t> anyone(1, residents - 1);

    for (std::size_t i = 0; i < field.count; ++i)
        frames[i] = field.resident(i).frames;

    const auto measured_from = field.now;
    const auto first_frames = frames;

    for (std::size_t second = 0; second < 180; ++second) {
        if (second == 20) {
            field.cluster(residents);
            arrived = field.now;
        }

        // Two residents act each second: scores for the first 90 s, then claims, requests the root consumes whether
        // they win or not. The first claim wins, after which nobody scores.
        for (int n = 0; n < 2; ++n) {
            const auto i = anyone(random);
            const auto slot = static_cast<std::uint8_t>(field.team(i));

            if (second < 90) {
                require(field.press<Score>(i), "a score next to carriers");
                ++scores;
                probes.push_back(
                    {.at = field.now, .timeline_event = false, .slot = slot, .value = field.lvar(i, slot)});
            } else if (field.press<Claim>(i)) {
                ++claims;
            }
        }

        // The organizer awards every 10 s: a timeline event to every resident and 5 points from the root's component.
        if (second % 10 == 5) {
            const auto slot = static_cast<std::uint8_t>((second / 10) % 2);
            require(field.award(slot), "an award is a root event");
            ++awards;
            probes.push_back(
                {.at = field.now, .timeline_event = true, .slot = 0, .value = field.referee().timeline_events()});
            probes.push_back(
                {.at = field.now, .timeline_event = false, .slot = slot, .value = field.referee().lvar(slot)});
        }

        for (int tick = 0; tick < 50; ++tick) {
            field.pass(20ms);
            std::erase_if(probes, [&](const Probe& probe) {
                if (probe.timeline_event ? !field.every_device_applied(probe.value)
                                         : !field.every_device_reads(probe.slot, probe.value))
                    return false;

                (probe.timeline_event ? event_ms : lvar_ms)
                    .push_back(static_cast<double>((field.now - probe.at).count()));
                return true;
            });
        }

        if (arrived && !downloaded && field.node(residents).status() == Status::Loaded)
            downloaded = field.now - *arrived;

        for (std::size_t i = 0; i < field.count; ++i) {
            busiest[i] = std::max(busiest[i], field.resident(i).frames - frames[i]);
            frames[i] = field.resident(i).frames;
        }
    }

    const auto seconds = static_cast<double>((field.now - measured_from).count()) / 1000.0;
    double average = 0; ///< The largest average rate of any device.
    double total = 0;
    std::size_t burst = 0;
    std::map<std::uint8_t, std::size_t> tags;

    for (std::size_t i = 0; i < field.count; ++i) {
        average = std::max(average, static_cast<double>(field.resident(i).frames - first_frames[i]) / seconds);
        total += static_cast<double>(field.resident(i).frames - first_frames[i]);
        burst = std::max(burst, busiest[i]);

        for (const auto& [tag, sent] : field.resident(i).sent)
            tags[tag] += sent;
    }

    const auto describe = [](std::vector<double> values) {
        if (values.empty())
            return std::string("none");

        std::sort(values.begin(), values.end());
        const auto seconds = [](double ms) {
            return std::to_string(static_cast<double>(std::lround(ms / 10.0)) / 100.0).substr(0, 4);
        };
        return "median " + seconds(values[values.size() / 2]) + " s, 90th percentile " +
               seconds(values[values.size() * 9 / 10]) + " s, max " + seconds(values.back()) + " s over " +
               std::to_string(values.size());
    };

    std::cout << "congestion, " << residents << " residents and the root in reach, 30 % loss, " << seconds
              << " s: " << scores << " scores, " << claims << " claims, " << awards << " awards\n"
              << "  frames per device per second: " << total / seconds / static_cast<double>(field.count)
              << " on average over all devices, at most " << average << " for one device, at most " << burst
              << " in one second\n"
              << "  timeline events on every playing resident: " << describe(event_ms) << "\n"
              << "  LVar values on every playing device: " << describe(lvar_ms) << " (" << probes.size()
              << " still open at the end)\n"
              << "  download of " << package.size() << " B to resident 20 while they play: "
              << (downloaded ? std::to_string(static_cast<double>(downloaded->count()) / 1000.0) + " s after it arrived"
                             : std::string("not done"))
              << "\n  frames by tag:";

    for (const auto& [tag, sent] : tags)
        std::cout << " 0x" << std::hex << static_cast<int>(tag) << std::dec << "=" << sent;

    std::cout << "\n";
    require(downloaded.has_value(), "resident 20 downloads the package while the others play");
    require(average <= 4.0, "no device sends more than the budget's 4 frames/s on average");
    require(burst <= 8, "nor more than its burst and its rate in one second");
    require(probes.size() <= 4, "every probe but the last few arrived everywhere");
    require(field.referee().timeline_events() == awards + 1, "the awards and one won");

    for (std::size_t i = 0; i < field.count; ++i)
        require(field.node(i).error() == std::nullopt, "nobody failed");
}

/**
 * Fifty devices on a 10 × 5 grid 5 m apart, each hearing only the devices beside it (not diagonally), 10 % of frames
 * lost. The root sits in the middle of the left edge, so the far corners are 11 hops away. The root starts the session,
 * the organizer awards four times and every player device then claims once. Measures by hops from the root how long the
 * start, the awards and the acknowledgment of each claim take to arrive, and what the devices put on the air from the
 * start to 60 s after the last claim, Flood's rebroadcasts included, with Flood's TTL `ttl` on every resident, or with
 * the TTL each resident adapts (`Airtime::flood`) from `start` when `ttl` is 0. Requires only what does not depend on
 * the TTL: the start and every award reach every resident, and the root applies no claim twice.
 *
 * With `use_ns3` the frames go over ns-3's ESP-NOW MAC and PHY with the `ns3_` path loss and fading, the grid
 * `ns3_spacing` apart, and the residents poll out of step and handle frames in their loop, as the firmware does;
 * nothing is lost at random, only to path loss, fading and collisions. There a step on the grid is not a radio hop:
 * diagonal and longer links work some of the time.
 */
void area(std::uint8_t ttl, std::uint8_t start) {
    constexpr std::size_t columns = 10, rows = 5, middle = rows / 2;
    constexpr auto limit = 180'000ms, claim_limit = 60'000ms;
    // Schwi's radio: a 6 m reach and frames lost at random. ns-3's: lost to the PHY and to collisions only.
    const auto spacing = use_ns3 ? ns3_spacing : 5.0;
    const auto loss = use_ns3 ? 0.0 : 0.1;
    flood_ttl = ttl;
    Field field(24, 25);

    // Before the session loads, which starts the adapting.
    for (std::size_t i = 0; i < field.count; ++i)
        field.node(i).airtime().flood().configure({.start = start});

    std::vector<std::size_t> hops(field.count);
    std::size_t next = 1;

    for (std::size_t column = 0; column < columns; ++column) {
        for (std::size_t row = 0; row < rows; ++row) {
            const auto i = column == 0 && row == middle ? root : next++;
            field.place(i, spacing * static_cast<double>(column), spacing * static_cast<double>(row));
            hops[i] = column + (row > middle ? row - middle : middle - row);
        }
    }

    const auto farthest = *std::max_element(hops.begin(), hops.end());
    field.set_loss(loss);
    field.create();
    field.act(root, [](Node& n, std::uint64_t local) { n.start(local); });

    /// Per resident, when something first held, from `from`; nothing if it did not within the limit.
    using Arrivals = std::vector<std::optional<double>>;

    /// Notes in `out` the residents for which `holds` now holds; whether it holds for every resident.
    const auto note = [&](Arrivals& out, const std::function<bool(std::size_t)>& holds,
                          std::chrono::milliseconds from) {
        bool all = true;

        for (std::size_t i = 1; i < field.count; ++i) {
            if (!out[i] && holds(i))
                out[i] = static_cast<double>((field.now - from).count()) / 1000.0;

            all = all && out[i].has_value();
        }

        return all;
    };

    const auto watch = [&](const std::function<bool(std::size_t)>& holds, std::chrono::milliseconds from,
                           std::chrono::milliseconds until) {
        Arrivals out(field.count);

        while (!note(out, holds, from) && field.now < until)
            field.pass(100ms);

        return out;
    };

    const auto active = watch([&](std::size_t i) { return field.node(i).status() == Status::Loaded && field.node(i).device().active(); },
                              field.now, field.now + limit);

    // Measure the air from here: every resident plays.
    std::vector<std::size_t> on_air(field.count), own(field.count), bytes_on_air(field.count);
    std::vector<double> air_on_air(field.count);

    for (std::size_t i = 0; i < field.count; ++i) {
        on_air[i] = field.resident(i).air._sent;
        bytes_on_air[i] = field.resident(i).air._bytes;
        air_on_air[i] = field.resident(i).air._air;
        own[i] = field.resident(i).frames;
    }

    const auto measured_from = field.now;
    std::vector<Arrivals> awards;
    std::vector<std::chrono::milliseconds> given;

    for (std::uint32_t k = 1; k <= 4; ++k) {
        require(field.award(k % 2 == 1 ? Red : Blue), "an award is a root event");
        const auto at = field.now;
        given.push_back(at);
        // Watch each award for 2 s before the next; the last one until every resident has applied it.
        awards.push_back(watch([&](std::size_t i) { return field.node(i).status() == Status::Loaded && field.timeline_events(i) >= k; },
                               at, k < 4 ? at + 2000ms : at + limit));

        if (k < 4)
            field.pass(at + 2000ms - field.now);
    }

    // Awards not yet seen by a resident when their 2 s were up: completed while waiting for the last.
    for (std::uint32_t k = 1; k < 4; ++k) {
        for (std::size_t i = 1; i < field.count; ++i) {
            if (!awards[k - 1][i] && awards[3][i])
                awards[k - 1][i] = *awards[3][i] + static_cast<double>((given[3] - given[k - 1]).count()) / 1000.0;
        }
    }

    require(field.settle([&] { return field.every_device_reads(Red, 10) && field.every_device_reads(Blue, 10); },
                         limit)
                .has_value(),
            "both teams' 10 points from the awards reach every device");

    // Every player device claims once, one every 200 ms in a random order; a claim is acknowledged when its outbox
    // empties.
    std::vector<std::size_t> order;

    for (std::size_t i = 1; i < field.count; ++i)
        order.push_back(i);

    std::shuffle(order.begin(), order.end(), std::mt19937_64{ttl});
    std::vector<std::optional<std::chrono::milliseconds>> pressed(field.count);
    Arrivals claimed(field.count);

    const auto acknowledged = [&](std::size_t i) {
        return pressed[i] && field.run(i).outbox().requests().empty();
    };

    for (const auto i : order) {
        require(field.press<Claim>(i), "a claim with 10 points is an event");
        pressed[i] = field.now;

        for (int step = 0; step < 2; ++step) {
            field.pass(100ms);
            note(claimed, acknowledged, 0ms);
        }
    }

    // The claims get 60 s after the last, and the air is measured to the end of them whatever the TTL.
    const auto end = field.now + claim_limit;

    while (field.now < end) {
        field.pass(100ms);
        note(claimed, acknowledged, 0ms);
    }

    const auto seconds = static_cast<double>((field.now - measured_from).count()) / 1000.0;

    for (std::size_t i = 1; i < field.count; ++i) {
        const auto applied = field.referee().applied(mac(i));
        require(applied <= 1, "the root applies a claim at most once");
        require(!claimed[i] || applied == 1, "an acknowledged claim was applied");
    }

    for (std::size_t i = 0; i < field.count; ++i)
        require(field.node(i).error() == std::nullopt, "nobody failed");

    const auto describe = [](std::vector<double> values, std::size_t of) {
        if (values.empty())
            return std::string("none of ") + std::to_string(of);

        std::sort(values.begin(), values.end());
        const auto format = [](double s) {
            char out[16];
            std::snprintf(out, sizeof out, "%.1f", s);
            return std::string(out);
        };
        return (values.size() == of ? std::string() : std::to_string(values.size()) + "/" + std::to_string(of) + " ") +
               format(values[values.size() / 2]) + "/" + format(values.back());
    };

    std::cout << "area, 50 devices on a 10 x 5 grid "
              << (use_ns3 ? "on ns-3's ESP-NOW radio (" + std::to_string(int(ns3_tx_power_dbm)) +
                                " dBm, path loss exponent " + std::to_string(ns3_path_loss_exponent).substr(0, 3) +
                                ", Rayleigh fading, " + std::to_string(int(spacing)) + " m apart)"
                          : std::string("on Schwi's radio (10 % loss)"))
              << ", Flood TTL " << (ttl ? std::to_string(ttl) : "adapted from " + std::to_string(start))
              << ": by grid steps from the root (radio hops on Schwi's radio), "
              << "median/max seconds (n/m where only n of m arrived: within " << limit.count() / 1000
              << " s, claims within " << claim_limit.count() / 1000 << " s of the last)\n"
              << "  steps residents start        awards       claim acked  on air/s (own)  TTL at the end\n";

    for (std::size_t hop = 1; hop <= farthest; ++hop) {
        std::vector<double> started, noticed, acked;
        std::size_t residents = 0;
        double air = 0, sent = 0;
        unsigned low = 255, high = 0;

        for (std::size_t i = 1; i < field.count; ++i) {
            if (hops[i] != hop)
                continue;

            ++residents;
            low = std::min<unsigned>(low, field.node(i).airtime().flood().ttl());
            high = std::max<unsigned>(high, field.node(i).airtime().flood().ttl());
            air += static_cast<double>(field.resident(i).air._sent - on_air[i]) / seconds;
            sent += static_cast<double>(field.resident(i).frames - own[i]) / seconds;

            if (active[i])
                started.push_back(*active[i]);

            for (const auto& award : awards) {
                if (award[i])
                    noticed.push_back(*award[i]);
            }

            if (claimed[i])
                acked.push_back(*claimed[i] - static_cast<double>(pressed[i]->count()) / 1000.0);
        }

        // With a fixed TTL the adapted one is computed but never used.
        const auto range = ttl ? std::string("-") : std::to_string(low) + "-" + std::to_string(high);
        char line[160];
        std::snprintf(line, sizeof line, "  %5zu %6zu %-12s %-12s %-12s %.2f (%.2f)  %s\n", hop, residents,
                      describe(started, residents).c_str(), describe(noticed, 4 * residents).c_str(),
                      describe(acked, residents).c_str(), air / static_cast<double>(residents),
                      sent / static_cast<double>(residents), range.c_str());
        std::cout << line;
    }

    std::size_t acks = 0, all_air = 0, raised = 0, lowered = 0, all_bytes = 0;
    double all_us = 0;

    for (std::size_t i = 0; i < field.count; ++i) {
        acks += i != root && claimed[i];
        all_air += field.resident(i).air._sent - on_air[i];
        all_bytes += field.resident(i).air._bytes - bytes_on_air[i];
        all_us += field.resident(i).air._air - air_on_air[i];
        raised += field.node(i).airtime().flood()._raised;
        lowered += field.node(i).airtime().flood()._lowered;
    }

    std::cout << "  root on air " << static_cast<double>(field.resident(root).air._sent - on_air[root]) / seconds
              << "/s; all devices " << static_cast<double>(all_air) / seconds << " frames/s over " << seconds << " s; "
              << acks << " of " << field.count - 1 << " claims acknowledged; per device per minute "
              << static_cast<int>(static_cast<double>(all_air) / field.count / seconds * 60) << " frames, "
              << static_cast<int>(static_cast<double>(all_bytes) / field.count / seconds * 60) << " B, "
              << static_cast<int>(all_us / field.count / seconds * 60 / 1000) << " ms on air";

    if (!ttl)
        std::cout << "; root TTL " << int{field.node(root).airtime().flood().ttl()} << " at the end; TTLs raised "
                  << raised << " times, lowered " << lowered;

    std::cout << "\n";

    for (std::size_t i = 1; i < field.count; ++i) {
        require(active[i].has_value(), "the start reaches every resident");
        require(awards[3][i].has_value(), "every award reaches every resident");
    }
}

/// Median, 90th percentile and maximum of `values`, in seconds from milliseconds, and how many.
std::string spread(std::vector<double> values) {
    if (values.empty())
        return "none";

    std::sort(values.begin(), values.end());
    char out[96];
    std::snprintf(out, sizeof out, "%.2f/%.2f/%.2f s (n=%zu)", values[values.size() / 2] / 1000,
                  values[std::min(values.size() - 1, values.size() * 9 / 10)] / 1000, values.back() / 1000,
                  values.size());
    return out;
}

/**
 * `devices` devices (the root and players) at random in a 10 m square, one collision domain on ns-3's radio (on
 * Schwi's, everyone in reach), playing for 120 s after every player picked a flag: every player scores once per 30 s
 * at a random time (a request to the root and an LVar component the state carriers gossip), the organizer awards
 * every 10 s, and in the last 30 s two players a second claim. Measures what the real runtime puts on the air, Flood's
 * rebroadcasts included: frames and airtime per second, the busiest second, the share of frames each other device
 * received, and how long scores and awards take to reach every device. A measurement:
 * requires only that play went on.
 */
void crowd(std::size_t devices, std::uint64_t seed) {
    const auto players = devices - 1;
    Field field(players / 2, players - players / 2);
    std::mt19937_64 random{seed};
    std::uniform_real_distribution<> at(0, 10);

    for (std::size_t i = 0; i < field.count; ++i)
        field.place(i, at(random), at(random));

    const auto created = field.now;
    field.create();
    field.start();
    field.settle([&] {
        for (std::size_t i = 1; i < field.count; ++i) {
            if (field.node(i).status() != Status::Loaded || !field.node(i).device().active())
                return false;
        }

        return true;
    });
    const auto joined = field.now - created;

    for (std::size_t i = 1; i < field.count; ++i)
        field.press<Pick>(i);

    field.pass(5000ms);

    struct Probe {
        std::chrono::milliseconds at;
        bool timeline_event;
        std::uint8_t slot;
        std::uint32_t value;
    };

    std::vector<Probe> probes;
    std::vector<double> event_ms, lvar_ms, busiest_air;
    std::vector<double> next_score(field.count);
    std::uniform_real_distribution<> phase(0, 30);
    std::size_t scores = 0, claims = 0, awards = 0;
    std::uniform_int_distribution<std::size_t> anyone(1, players);

    for (std::size_t i = 1; i < field.count; ++i)
        next_score[i] = phase(random);

    const auto air = [&] {
        double us = 0;
        std::size_t frames = 0;

        for (std::size_t i = 0; i < field.count; ++i) {
            us += field.resident(i).air._air;
            frames += field.resident(i).air._sent;
        }

        return std::pair{us, frames};
    };

    const auto [first_us, first_frames] = air();
    const auto first_received = field.received;
    const auto from = field.now;
    auto last_us = first_us;

    for (std::size_t second = 0; second < 120; ++second) {
        for (std::size_t i = 1; second < 90 && i < field.count; ++i) {
            if (next_score[i] <= static_cast<double>(second)) {
                next_score[i] += 30;
                const auto slot = static_cast<std::uint8_t>(field.team(i));

                if (field.press<Score>(i)) {
                    ++scores;
                    probes.push_back({.at = field.now, .timeline_event = false, .slot = slot, .value = field.lvar(i, slot)});
                }
            }
        }

        for (int n = 0; second >= 90 && n < 2; ++n)
            claims += field.press<Claim>(anyone(random));

        if (second % 10 == 5) {
            const auto slot = static_cast<std::uint8_t>((second / 10) % 2);
            field.award(slot);
            ++awards;
            probes.push_back({.at = field.now, .timeline_event = true, .slot = 0, .value = field.referee().timeline_events()});
        }

        // Checked after every 20 ms loop, so a latency is exact to the loop.
        for (const auto end = from + std::chrono::seconds(second + 1); field.now < end;) {
            field.pass(20ms);
            std::erase_if(probes, [&](const Probe& probe) {
                if (probe.timeline_event ? !field.every_device_applied(probe.value)
                                         : !field.every_device_reads(probe.slot, probe.value))
                    return false;

                (probe.timeline_event ? event_ms : lvar_ms).push_back(static_cast<double>((field.now - probe.at).count()));
                return true;
            });
        }

        const auto [us, frames] = air();
        busiest_air.push_back((us - last_us) / 1e6);
        last_us = us;
    }

    const auto [us, frames] = air();
    const auto seconds = static_cast<double>((field.now - from).count()) / 1000.0;
    const auto sent = static_cast<double>(frames - first_frames);
    // What the meshes lost, over the whole run: frames the radio queue had no room for, duplicate records given up
    // early, forwarded frames that expired, found no room, or were pushed out of a link's queue.
    std::uint64_t overflow = 0, seen_evicted = 0, expired = 0, pool_dropped = 0, egress_dropped = 0;

    for (std::size_t i = 0; i < field.count; ++i) {
        const auto& stats = field.resident(i).network->mesh().stats();
        overflow += field.resident(i).network->link().overflow();
        seen_evicted += stats.seen_evicted;
        expired += stats.expired;
        pool_dropped += stats.pool_dropped;
        egress_dropped += stats.egress_dropped;
    }

    std::printf("crowd mesh: %zu devices, seed %llu: everyone joined and started %.1f s after the session was made | "
                "radio queue overflow %llu, duplicate records evicted %llu, forwarded expired %llu, no room %llu, "
                "pushed out %llu\n",
                devices, static_cast<unsigned long long>(seed), static_cast<double>(joined.count()) / 1000.0,
                static_cast<unsigned long long>(overflow), static_cast<unsigned long long>(seen_evicted),
                static_cast<unsigned long long>(expired), static_cast<unsigned long long>(pool_dropped),
                static_cast<unsigned long long>(egress_dropped));
    std::printf("crowd: %zu devices, %s, seed %llu, %.0f s: %zu scores, %zu claims, %zu awards | air %.1f %% (busiest "
                "second %.1f %%), %.2f frames/s per device, each frame received by %.1f %% of the other devices | "
                "LVar value on every device %s, %zu open | award on every device %s\n",
                devices, use_ns3 ? "ns-3" : "Schwi", static_cast<unsigned long long>(seed), seconds, scores, claims,
                awards, 100 * (us - first_us) / 1e6 / seconds,
                100 * *std::max_element(busiest_air.begin(), busiest_air.end()),
                sent / seconds / static_cast<double>(field.count),
                100 * static_cast<double>(field.received - first_received) / sent / static_cast<double>(field.count - 1),
                spread(lvar_ms).c_str(), probes.size(), spread(event_ms).c_str());
    std::fflush(stdout);
}

/**
 * The session clock under crystal drift. Eleven devices on a line, 5 m apart on Schwi's radio (6 m reach: device k is k
 * hops from the root) or 12 m apart on ns-3's (`ns3_spacing`; some longer links work some of the time), each crystal off by a seeded draw within ±`ppm`. The root starts the session; the far half (devices
 * 6-10) leaves 30 s after the start and comes back after `minutes`; then the organizer pauses and resumes. Prints, at each
 * point, the largest difference between any device's session clock and the root's, so the error a start leaves by hop,
 * the drift that follows, and whether coming back or a new command corrects it. Measured on the runtime's own clock
 * (`GameClock`); the drift rate is an assumption.
 */
void clock_skew(std::uint64_t seed, double ppm, const std::vector<int>& minutes) {
    constexpr std::size_t length = 11, half = 6;
    const auto spacing = use_ns3 ? ns3_spacing : 5.0;
    std::mt19937_64 random{seed};

    for (const auto partition : minutes) {
        Field field(5, 5);

        for (std::size_t i = 0; i < field.count; ++i) {
            field.place(i, spacing * static_cast<double>(i));
            field.resident(i).ppm = i == root ? 0 : std::uniform_real_distribution<>(-ppm, ppm)(random);
        }

        field.create();
        field.start();

        // Each device's session clock minus the root's at this instant, in ms.
        const auto offsets = [&] {
            std::vector<double> out(field.count);
            const auto reference = static_cast<double>(
                field.node(root).device().clock().now(field.resident(root).local_at(field.now)));

            for (std::size_t i = 0; i < field.count; ++i)
                out[i] = static_cast<double>(field.node(i).device().clock().now(field.resident(i).local_at(field.now))) -
                         reference;

            return out;
        };

        const auto largest = [](const std::vector<double>& values) {
            double out = 0;

            for (const auto v : values)
                out = std::max(out, std::abs(v));

            return out;
        };

        // 10 s after the start, so that it reached every device; drift adds at most 0.5 ms meanwhile.
        field.pass(9'000ms);
        const auto started = offsets();
        field.pass(20'000ms);

        for (std::size_t i = half; i < length; ++i)
            field.away(i);

        field.pass(std::chrono::minutes(partition));
        const auto apart = offsets();

        for (std::size_t i = half; i < length; ++i)
            field.place(i, spacing * static_cast<double>(i));

        field.pass(10'000ms);
        const auto back = offsets();
        field.pause();
        field.act(root, [](Node& n, std::uint64_t local) { n.start(local); });
        field.pass(5'000ms);
        const auto resumed = offsets();

        std::printf("clock: %s, seed %llu, crystals within ±%.0f ppm, apart %d min | after the start, devices 1-10 "
                    "(ms):",
                    use_ns3 ? "ns-3" : "Schwi", static_cast<unsigned long long>(seed), ppm, partition);

        for (std::size_t i = 1; i < length; ++i)
            std::printf(" %.0f", started[i]);

        std::printf(" | largest: at the end of the partition %.0f ms, 10 s after coming back %.0f ms, after a pause and "
                    "resume %.0f ms\n",
                    largest(apart), largest(back), largest(resumed));
        std::fflush(stdout);
    }
}

} // namespace

int main(int argc, char** argv) {
    require(argc >= 3,
            "usage: flag_race_schwi_tests <bayou-js-dir> scenarios|congestion|area [--ns3] [ttl|adapted...]|crowd [--ns3] "
            "devices...|clock [--ns3]");
    package = read_package(argv[1], "flag-race");
    const std::string mode = argv[2];

    if (mode == "scenarios") {
        one_winner_and_catching_up();
        eight_teams();
        root_restart_applies_retries_once();
        lvars_along_a_line();
        pause_keeps_earlier_events();
        std::cout << "Flag-race scenarios passed\n";
    } else if (mode == "area") {
        int first = 3;

        if (argc > 3 && std::string(argv[3]) == "--ns3") {
#ifndef TET_SCHWI_NS3
            require(false, "--ns3 needs a build with SCHWI_WITH_NS3=ON");
#endif
            use_ns3 = true;
            ++first;
        }

        // A fixed TTL each, or `adapted` (also with none) for the one `Airtime::flood` adapts from 10, or `adapted/N`
        // for the one it adapts from N.
        if (argc == first) {
            area(0, 10);
        } else {
            for (int i = first; i < argc; ++i) {
                const std::string ttl = argv[i];

                if (ttl.starts_with("adapted"))
                    area(0, ttl.size() > 8 ? static_cast<std::uint8_t>(std::stoi(ttl.substr(8))) : 10);
                else
                    area(static_cast<std::uint8_t>(std::stoi(ttl)), 10);
            }
        }

        std::cout << "Flag-race area passed\n";
    } else if (mode == "crowd") {
        // crowd [--ns3] devices... : one session per device count, seeds 1-3.
        int first = 3;

        if (argc > 3 && std::string(argv[3]) == "--ns3") {
#ifndef TET_SCHWI_NS3
            require(false, "--ns3 needs a build with SCHWI_WITH_NS3=ON");
#endif
            use_ns3 = true;
            ++first;
        }

        for (int i = first; i < argc; ++i) {
            for (std::uint64_t seed = 1; seed <= 3; ++seed) {
                measurement_seed = seed;
                crowd(static_cast<std::size_t>(std::stoul(argv[i])), seed);
            }
        }
    } else if (mode == "clock") {
        // clock [--ns3]: partitions of 1, 5 and 15 minutes; crystals within ±20 ppm and ±50 ppm; seeds 1-3.
        if (argc > 3 && std::string(argv[3]) == "--ns3") {
#ifndef TET_SCHWI_NS3
            require(false, "--ns3 needs a build with SCHWI_WITH_NS3=ON");
#endif
            use_ns3 = true;
        }

        for (const double ppm : {20.0, 50.0}) {
            for (std::uint64_t seed = 1; seed <= 3; ++seed) {
                measurement_seed = seed;
                clock_skew(seed, ppm, {1, 5, 15});
            }
        }
    } else {
        require(mode == "congestion", "a mode: scenarios, congestion or area");
        congestion();
        std::cout << "Flag-race congestion passed\n";
    }
}
