// GhostBuster (ts/games/ghostbuster, tet/docs/ghostbuster-game.md) through Node over the Schwi radio, in
// the default mode, the full root playing the rule-less organizer. One device of each class: a charger refills a pack at touch, a beam
// leaves a ghost untouched, an angry ghost drains a pack in reach and an artefact near it, a beaming pack charges an
// artefact whose rate its buttons raised, and drains a portal, ten times faster while a charger's button is held,
// until it closes for good. The root's actual view of every device is the device's state as played.
#include "bricks/tet/bayou/root_services.hpp"
#include "support/recording_hardware.hpp"
#include "support/runtime_packages.hpp"
#include "support/schwi_common.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <functional>
#include <iostream>
#include <memory>
#include <random>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

namespace tet = bricks::tet;
namespace bayou = tet::bayou;
using namespace tet::test;

/// Schwi's signal strength as the radio would report it: whole dBm, none if the backend gave none.
std::optional<std::int8_t> dbm(double rssi) {
    if (std::isnan(rssi))
        return std::nullopt;

    return static_cast<std::int8_t>(std::clamp(std::lround(rssi), -128l, 127l));
}

enum : std::size_t { Root, Charger, Ghost, Artefact, Portal, Pat, Count };

/// The class each device declares.
constexpr std::array<const char*, Count> classes{"organizer", "charger", "ghost", "artefact", "portal", "pack"};

std::vector<std::uint8_t> package;
std::filesystem::path archive;

constexpr std::uint64_t mac(std::size_t index) {
    return 0x02'00'00'00'00'00ULL + index;
}

struct Act {
    std::function<void(std::uint64_t local_ms)> run;
};

struct Resident {
    std::size_t index;
    std::uint64_t skew;
    std::chrono::milliseconds now{0};
    // As on a device: a 576 KiB journal (tet/docs/runtime.md#journal).
    esp_partition_t journal{144 * 4096}, first{32 * 4096}, second{32 * 4096};
    std::mt19937_64 random;
    SchwiTransport transport;
    std::unique_ptr<Router> router;
    std::unique_ptr<tet::test::Node> node;

    explicit Resident(std::size_t i)
        : index(i), skew(1000 + 333'333 * i), random(i),
          transport(SchwiAddress{.value = static_cast<std::uint8_t>(i + 1)}) {
        router = std::make_unique<Router>(transport, Router::Config{.ttl = tet::fixed_flood_ttl});
        tet::test::Node::RootServices services;

        if (index == Root)
            services = bayou::file_root_services(archive, {.class_arena_bytes = bayou::SessionGame::arena_bytes,
                                                           .total_arena_bytes = bayou::SessionGame::arena_bytes});

        node = std::make_unique<tet::test::Node>(
            tet::test::Node::Storage{.journal = &journal, .first_library = &first, .second_library = &second},
            mac(index), "generic", classes[index], Router::max_payload_size, index == Root, [this] { return random(); },
            tet::RootType::Full, std::move(services));
        node->send = [this](const std::vector<std::uint8_t>& bytes, std::uint8_t ttl) {
            router->send(packet(bytes), ttl);
        };
        node->send_nearby = [this](const std::vector<std::uint8_t>& bytes) { router->send(packet(bytes), 0); };
        router->register_callback([this](Packet received) {
            node->receive(mac(received.source.value - 1u), received.payload, local(), received.rssi);
        });
        transport.register_callback([this](Packet packet) { router->handle_packet(packet); });
    }

    std::uint64_t local() const {
        return static_cast<std::uint64_t>(now.count()) + skew;
    }

    static Packet packet(const std::vector<std::uint8_t>& bytes) {
        return {.source = {}, .target = SchwiTransport::broadcast_address(), .source_seq = 0, .payload = bytes};
    }
};

struct State {
    std::unique_ptr<Resident> resident;
};

/// A field where the strength falls 4 dB a metre from −30 dBm and reach ends at 12.5 m: tet's default thresholds, the
/// original's −50 and −70 dBm, make up to 5 m touch and up to 10 m near. The root in the middle reaches everyone 9 m
/// out; devices on opposite sides do not hear each other.
struct Field {
    schwi::Simulation sim{{.radio = {.rssi_from_distance = [](double distance) { return -30.0 - 4 * distance; },
                                     .reachability_threshold = -80.0,
                                     .delivery_delay = 2ms}}};
    std::vector<schwi::TypedDeviceHandle<State>> nodes;
    std::chrono::milliseconds now{0};
    std::uint64_t setup = 0;

    Field() {
        const auto type = sim.add_device_class(
            [index = std::size_t{0}]() mutable { return State{.resident = std::make_unique<Resident>(index++)}; },
            schwi::on<Act>([](schwi::Context& ctx, State& state, const Act& act) {
                bind(ctx, *state.resident);
                act.run(state.resident->local());
            }),
            schwi::on<schwi::PacketReceived>([](schwi::Context& ctx, State& state, const schwi::PacketReceived& event) {
                bind(ctx, *state.resident);
                state.resident->transport.handle_radio_receive(event.payload, dbm(event.rssi));
            }));

        // The charger north, the ghost south, the artefact east, the portal west; Pat with the root in the middle.
        const std::array<schwi::Position, Count> at{{{0, 0}, {0, 9}, {0, -9}, {9, 0}, {-9, 0}, {0, 0}}};

        for (std::size_t i = 0; i < Count; ++i) {
            nodes.push_back(sim.add_device(type));
            sim.set_position(nodes[i], at[i]);
        }

        // The thresholds and rates are the setup's, per device; these are the original's
        // (tet/docs/ghostbuster-game.md).
        const auto index = tet::decode_package_index(package);
        const auto values = [&](std::initializer_list<std::pair<const char*, std::uint32_t>> named) {
            std::vector<tet::Setup::Value> out;

            for (const auto& [name, value] : named) {
                const auto key =
                    std::ranges::find(index.keys, std::string_view(name), [](const auto& k) { return k.name; });
                require(key != index.keys.end(), "a GhostBuster setup key");
                out.push_back({.key = key->key, .value = value});
            }

            return out;
        };
        const tet::Setup plan{
            .name = "ghostbuster",
            .revision = 1,
            .game = index.name,
            .rows = {{.match = tet::Setup::Row::mac_match,
                      .id = mac(Artefact),
                      .values = values({{"goal", 9000},
                                        {"green", 90},
                                        {"artefactHaunted", 100},
                                        {"artefactChargeRate", 1},
                                        {"artefactDrainRate", 2}})},
                     {.match = tet::Setup::Row::mac_match,
                      .id = mac(Portal),
                      .values = values({{"portalAttack", 1}, {"portalBlast", 10}, {"portalStart", 3333}})},
                     {.match = tet::Setup::Row::mac_match,
                      .id = mac(Pat),
                      .values = values({{"packDrain", 1}, {"packFireDrain", 5}, {"packHaunted", 40}})}}};

        for (std::size_t i = 0; i < Count; ++i)
            node(i).library().put(package);

        setup = node(Root).library().put(tet::encode(plan));
    }

    static void bind(schwi::Context& ctx, Resident& resident) {
        resident.now = std::chrono::duration_cast<std::chrono::milliseconds>(ctx.now().time_since_epoch());
        resident.transport.bind(ctx);
    }

    Resident& resident(std::size_t i) {
        return *sim.state(nodes[i]).resident;
    }

    tet::test::Node& node(std::size_t i) {
        return *resident(i).node;
    }

    void act(std::size_t i, std::function<void(tet::test::Node&, std::uint64_t)> action) {
        now += 5ms;
        sim.at(now, nodes[i], Act{.run = [this, i, action](std::uint64_t local) { action(node(i), local); }});
        sim.run_until(schwi::Simulation::TimePoint{now});
    }

    void pass(std::chrono::milliseconds duration) {
        for (const auto end = now + duration; now < end; now += 20ms) {
            for (std::size_t i = 0; i < Count; ++i)
                sim.at(now + 20ms, nodes[i], Act{.run = [this, i](std::uint64_t local) { node(i).poll(local); }});

            sim.run_until(schwi::Simulation::TimePoint{now + 20ms});
        }
    }

    void move(std::size_t i, schwi::Position to) {
        sim.set_position(nodes[i], to);
    }

    /// Device `i`'s button, held or released.
    void hold(std::size_t i, bool held) {
        node(i).hardware().set("button", held ? 1 : 0);
    }

    bool input(std::size_t i, const std::string& name) {
        bool applied = false;
        act(i, [&](tet::test::Node& n, std::uint64_t local) { applied = n.input(name, local); });
        return applied;
    }

    std::string shown(std::size_t i) {
        act(i, [](tet::test::Node& n, std::uint64_t local) { n.tick(local); });
        return node(i).hardware()._shown.value_or("");
    }

    /// A state value, by its name in the render.
    std::uint64_t value(std::size_t i, const std::string& word) {
        const auto text = shown(i);
        const auto at = text.find(word + "=");
        require(at != std::string::npos, "the device renders the word");
        return std::stoull(text.substr(at + word.size() + 1));
    }

    /// Passes time a second at a time until `done`, for at most `limit`; whether it got done.
    bool settle(const std::function<bool()>& done, std::chrono::milliseconds limit = 30'000ms) {
        for (auto waited = 0ms; !done(); waited += 1000ms) {
            if (waited >= limit)
                return false;

            pass(1000ms);
        }

        return true;
    }

    const tet::test::Node::PartialRun& run(std::size_t i) {
        const auto* out = node(i).partial();
        require(out != nullptr, "the default mode plays as a partial run");
        return *out;
    }

    /// The root holds every record device `i` made and has acknowledged it, and its actual view is the device's state.
    bool agreed(std::size_t i) {
        const auto* device = run(Root).views()->device(mac(i));
        const auto& records = run(i).records();
        return device != nullptr && records.acked() == records.made() && device->admitted == records.made() &&
               device->view->actual() == run(i).local()->state();
    }
};

void play() {
    Field field;
    field.act(Root, [&](tet::test::Node& n, std::uint64_t local) { n.create_session(field.setup, local); });
    field.pass(3000ms);

    for (std::size_t i = 1; i < Count; ++i)
        require(field.node(i).status() == tet::test::Node::Status::Loaded && field.node(i).partial(),
                "every device plays");

    for (const auto i : {Charger, Ghost, Pat})
        field.hold(i, false);

    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
    field.pass(3000ms);
    require(field.value(Pat, "charge") == 0 && field.shown(Artefact).starts_with("red"), "packs start empty");
    require(field.value(Portal, "energy") == 3333 && field.shown(Portal).starts_with("open"), "the portal a third open");
    field.hold(Pat, true);
    field.pass(2000ms);
    require(field.value(Pat, "beam") == 0, "an empty pack does not beam");
    field.hold(Pat, false);

    // At touch of the charger the pack refills; there it beams and stays full.
    field.move(Pat, {1, 9});
    require(field.settle([&] { return field.value(Pat, "charge") == 360; }, 15'000ms), "the charger refills the pack");
    field.hold(Pat, true);
    field.pass(3000ms);
    require(field.value(Pat, "beam") == 1 && field.value(Pat, "charge") >= 340, "it beams, refilled at the charger");
    field.hold(Pat, false);
    field.pass(2000ms);
    require(field.value(Pat, "beam") == 0, "released, the beam is off");

    // The beam repels ghosts in the players' rules only: a ghost beamed at changes nothing and makes no record.
    field.move(Pat, {1, -9});
    field.hold(Pat, true);
    const auto ghost_records = field.run(Ghost).records().made();
    // The charger, out of reach, still counts until it leaves, 3 s after it was last heard.
    field.pass(8000ms);
    const auto beamed = field.value(Pat, "charge");
    require(field.value(Pat, "beam") == 1 && beamed < 330, "Pat beams at the ghost, draining ten a second");
    require(field.run(Ghost).records().made() == ghost_records && field.value(Ghost, "angry") == 0,
            "the ghost is not affected");
    field.hold(Pat, false);

    // An angry ghost drains a pack in reach, from 9 m too (near, the original's −70 dBm).
    field.move(Pat, {0, 0});
    field.hold(Ghost, true);
    require(field.settle([&] { return field.value(Ghost, "angry") == 1; }, 3000ms), "the ghost's button angers it");
    require(field.settle([&] { return field.value(Pat, "charge") == 0; }, 8000ms), "an angry ghost drains Pat");
    field.hold(Ghost, false);
    require(field.settle([&] { return field.value(Ghost, "angry") == 0; }, 3000ms), "released, it calms");

    // The artefact: its Right button raises the charge rate to 5, so a beam at touch out-charges its fade of 4 a
    // second (by default it would not: 2 against 4).
    for (int i = 0; i < 4; ++i)
        require(field.input(Artefact, "right"), "Right raises the charge rate");

    require(field.value(Artefact, "chargeRate") == 5, "the charge rate is 5");
    field.move(Pat, {1, 9});
    require(field.settle([&] { return field.value(Pat, "charge") == 360; }, 15'000ms), "Pat refills");
    field.move(Pat, {9, 1});
    field.hold(Pat, true);
    require(field.settle([&] { return field.shown(Artefact).starts_with("green"); }, 30'000ms),
            "a beam charges the artefact past 90: green");
    field.hold(Pat, false);
    require(field.input(Artefact, "left") && field.value(Artefact, "chargeRate") == 4, "Left lowers it");

    // An angry ghost near the artefact empties it at 200 a second.
    field.move(Ghost, {9, -1});
    field.hold(Ghost, true);
    require(field.settle([&] { return field.value(Artefact, "charge") == 0; }, 5000ms), "an angry ghost drains it");
    require(field.shown(Artefact).starts_with("red"), "red again");
    field.hold(Ghost, false);
    field.move(Ghost, {0, -9});

    // The portal: its button cycles the colour; a beam at touch takes 2 a second, 20 while a charger's button is held.
    require(field.input(Portal, "button") && field.value(Portal, "hue") == 1, "the button cycles the colour");
    field.move(Charger, {-9, 2});
    field.move(Pat, {-9, -1});
    require(field.settle([&] { return field.value(Pat, "charge") == 360; }, 15'000ms), "Pat refills beside the portal");
    field.hold(Pat, true);
    field.pass(5000ms);
    const auto attacked = field.value(Portal, "energy");
    require(attacked < 3333 && attacked >= 3333 - 14, "a beam takes 2 a second");
    field.hold(Charger, true);
    require(field.settle([&] { return field.value(Portal, "boost") > 0; }, 3000ms), "the admin button boosts");
    field.pass(5000ms);
    require(field.value(Portal, "energy") <= attacked - 60, "boosted, the beam takes 20 a second");
    require(field.settle([&] { return field.value(Portal, "energy") == 0; }, 200'000ms), "the portal is drained");
    require(field.shown(Portal).starts_with("closed"), "and closes");
    field.hold(Charger, false);
    field.pass(5000ms);
    require(field.value(Portal, "energy") == 0 && !field.input(Portal, "button"), "a closed portal ignores everything");
    field.hold(Pat, false);

    // The root replays every device's records as played.
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.pause(local); });

    for (std::size_t i = 1; i < Count; ++i)
        require(field.settle([&] { return field.agreed(i); }, 60'000ms), "the root's actual view is the device as played");

    for (std::size_t i = 0; i < Count; ++i)
        require(field.node(i).error() == std::nullopt, "nobody failed");

    std::cout << "ghostbuster: portal closed; records pack " << field.run(Pat).records().made() << ", portal "
              << field.run(Portal).records().made() << ", artefact " << field.run(Artefact).records().made()
              << ", ghost " << field.run(Ghost).records().made() << "\n";
}

/**
 * The goal invariant as the root checks it reads each artefact's goal from its setup values (`info`), 9,000 in this
 * setup: it holds while the lowest charge is 9,000 and breaks at 9,001.
 */
void goal() {
    using Invariants = tet::partial::Invariants;
    const auto index = tet::decode_package_index(package);
    const tet::PackageCode code = [&](tet::PackageIndex::Range range) {
        return std::string(reinterpret_cast<const char*>(package.data()) + range.offset, range.size);
    };
    const auto artefact = *index.find_class("artefact");
    const auto game =
        bayou::load_class<bayou::SessionGame>(index, code, artefact, std::nullopt, bayou::SessionGame::arena_bytes);
    std::vector<bayou::SetupEntry> row;

    for (const auto& [name, value] : {std::pair{"goal", 9000u},
                                      {"green", 90u},
                                      {"artefactHaunted", 100u},
                                      {"artefactChargeRate", 1u},
                                      {"artefactDrainRate", 2u}}) {
        const auto key = std::ranges::find(index.keys, std::string_view(name), [](const auto& k) { return k.name; });
        require(key != index.keys.end(), "a GhostBuster setup key");
        row.push_back({.key = key->key, .value = value});
    }

    // The charge: the one value of up to 10,000 that starts at 0, beside the goal at 9,000 and green at 90.
    auto state = game->initial({.row = row});
    std::size_t charge = 0;

    while (game->field(charge).max != 10'000 || game->value(state, charge) != 0)
        ++charge;

    Invariants invariants(code(index.invariants),
                          [&](const Invariants::Device&) { return game->initial({.row = row}); });
    const auto broken = [&](std::uint32_t lowest) {
        auto other = state;
        game->assign(state, charge, lowest);
        game->assign(other, charge, 9'500);
        const std::vector<Invariants::Device> devices{
            {.class_index = artefact, .id = mac(Artefact), .game = game.get(), .state = &state},
            {.class_index = artefact, .id = mac(Artefact) + 100, .game = game.get(), .state = &other}};
        return invariants.check(devices);
    };
    require(broken(9'000).empty(), "the goal holds at a lowest charge of 9,000");
    require(broken(9'001) == std::vector<Invariants::Violation>{{.name = "goal still open"}}, "and breaks at 9,001");
    std::cout << "ghostbuster: the root's goal invariant reads the setup's goal\n";
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: ghostbuster_schwi_tests <bayou-js-dir>");
    char pattern[] = "/tmp/tet-ghostbuster-XXXXXX";
    const char* directory = mkdtemp(pattern);
    require(directory != nullptr, "a temporary archive directory");
    archive = directory;
    package = read_package(argv[1], "ghostbuster");
    play();
    goal();
    std::filesystem::remove_all(archive);
    std::cout << "GhostBuster over Schwi passed\n";
}
