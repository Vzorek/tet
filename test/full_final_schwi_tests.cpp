// Local effects are final under a full root (tet/docs/neighborhood-interactions.md#local-effects-are-final), through
// Node over the Schwi radio: the full-ghosts example, its house (the singleton, with the global `lights`) played on the
// root and two player devices, in the default mode: each device plays its class in `LocalPlay` and sends every record
// to the root, which keeps its two views of each (`RootViews`). A bust reads the lights as the player last heard them
// published (`observe.global`, with the owner's game time at publishing); its ectoplasm is final, its score tentative.
// A player out of reach busts after the house switched the lights off: the root's should view drops the score and runs
// the merge action, and the player adopts the committed values. Also: a bust made in a pause the player did not hear
// is skipped, the root rebuilds its views after a restart, and a device's records made before a power cut go out after
// it. The root writes no device's state under remoteReconciliation "never", paused or not (full-ghosts-paused).
#include "support/recording_hardware.hpp"
#include "support/runtime_packages.hpp"
#include "support/schwi_common.hpp"

#include <algorithm>
#include <functional>
#include <iostream>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace {

namespace tet = bricks::tet;
namespace bayou = tet::bayou;
using namespace tet::test;

enum : std::size_t { Root, Ann, Ben, Count };

/// The player class's state words, its fields in name order.
enum : std::size_t { Ecto, Late, Score };


constexpr std::uint64_t mac(std::size_t index) {
    return 0x02'00'00'00'00'00ULL + index + 1;
}

struct Act {
    std::function<void(std::uint64_t local_ms)> run;
};

struct Resident {
    std::size_t index;
    std::uint64_t skew;
    std::chrono::milliseconds booted{0};
    std::chrono::milliseconds now{0};
    esp_partition_t journal{64 * 4096}, first{32 * 4096}, second{32 * 4096};
    std::mt19937_64 random;
    SchwiTransport transport;
    std::unique_ptr<Router> router;
    std::unique_ptr<tet::test::Node> node;

    explicit Resident(std::size_t i)
        : index(i), skew(1000 + 333'333 * i), random(i),
          transport(SchwiAddress{.value = static_cast<std::uint8_t>(i + 1)}) {
        boot();
        transport.register_callback([this](Packet packet) { router->handle_packet(packet); });
    }

    /// Starts the node again on its storage, as after a power cut.
    void boot() {
        node.reset();
        router = std::make_unique<Router>(transport, Router::Config{.ttl = tet::fixed_flood_ttl});
        node = std::make_unique<tet::test::Node>(
            tet::test::Node::Storage{.journal = &journal, .first_library = &first, .second_library = &second},
            mac(index), "generic", index == Root ? "house" : "player", Router::max_payload_size, index == Root,
            [this] { return random(); }, tet::RootType::Full);
        node->send = [this](const std::vector<std::uint8_t>& bytes, std::uint8_t ttl) {
            router->send(packet(bytes), ttl);
        };
        node->send_nearby = [this](const std::vector<std::uint8_t>& bytes) { router->send(packet(bytes), 0); };
        router->register_callback(
            [this](Packet received) { node->receive(mac(received.source.value - 1u), received.payload, local()); });
    }

    std::uint64_t local() const {
        return static_cast<std::uint64_t>((now - booted).count()) + skew;
    }

    static Packet packet(const std::vector<std::uint8_t>& bytes) {
        return {.source = {}, .target = SchwiTransport::broadcast_address(), .source_seq = 0, .payload = bytes};
    }
};

struct State {
    std::unique_ptr<Resident> resident;
};

struct Field {
    schwi::Simulation sim{{.radio = {.rssi_from_distance = [](double distance) { return -30.0 - distance; },
                                     .reachability_threshold = -36.0,
                                     .delivery_delay = 2ms}}};
    std::vector<schwi::TypedDeviceHandle<State>> nodes;
    std::chrono::milliseconds now{0};
    std::uint64_t setup = 0;

    explicit Field(const std::vector<std::uint8_t>& package) {
        const auto type = sim.add_device_class(
            [index = std::size_t{0}]() mutable { return State{.resident = std::make_unique<Resident>(index++)}; },
            schwi::on<Act>([](schwi::Context& ctx, State& state, const Act& act) {
                bind(ctx, *state.resident);
                act.run(state.resident->local());
            }),
            schwi::on<schwi::PacketReceived>([](schwi::Context& ctx, State& state, const schwi::PacketReceived& event) {
                bind(ctx, *state.resident);
                state.resident->transport.handle_radio_receive(event.payload);
            }));

        for (std::size_t i = 0; i < Count; ++i) {
            nodes.push_back(sim.add_device(type));
            near(i);
        }

        const auto index = tet::decode_package_index(package);
        const tet::Setup plan{.name = "ghosts", .revision = 1, .game = index.name, .entries = {}};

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

    /// Owner `i`'s publication key: its position among the members the root lists, plus two.
    std::uint32_t owner(std::size_t i) {
        return tet::test::owner_of(node(Root).device().state(), mac(i));
    }

    void near(std::size_t i) {
        sim.set_position(nodes[i], {.x = 1.5 * static_cast<double>(i), .y = 0.0});
    }

    void away(std::size_t i) {
        sim.set_position(nodes[i], {.x = 1000.0, .y = 0.0});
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

    void open() {
        act(Root, [this](tet::test::Node& n, std::uint64_t local) { n.create_session(setup, local); });
        pass(3000ms);
        act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
        pass(1000ms);
    }

    /// A power cut: `i` starts again from its journal.
    void restart(std::size_t i) {
        act(i, [this, i](tet::test::Node&, std::uint64_t) {
            resident(i).booted = resident(i).now;
            resident(i).skew = 0;
            resident(i).boot();
        });
    }

    bool input(std::size_t i, const std::string& event) {
        bool applied = false;
        act(i, [&](tet::test::Node& n, std::uint64_t local) { applied = n.input(event, local); });
        return applied;
    }

    const tet::test::Node::PartialRun& run(std::size_t i) {
        const auto* out = node(i).partial();
        require(out != nullptr, "the game with a full root plays as a partial run");
        return *out;
    }

    /// Value `index` of player `i`'s state on its device.
    std::uint64_t value(std::size_t i, std::size_t index) {
        return run(i).game()->value(run(i).local()->state(), index);
    }

    /// The root's views of player `i`.
    const tet::partial::RootViews::Device& views(std::size_t i) {
        const auto* device = run(Root).views()->device(mac(i));
        require(device != nullptr, "the root keeps views of every player");
        return *device;
    }

    /// Value `index` of the root's actual view of player `i`, or with `should` of its should view.
    std::uint64_t root(std::size_t i, std::size_t index, bool should = false) {
        const auto& views = *this->views(i).views;
        return run(i).game()->value(should ? views.should() : views.actual(), index);
    }

    /// Passes time a second at a time until `done`, for at most `limit`; whether it got done.
    bool settle(const std::function<bool()>& done, std::chrono::milliseconds limit = 120'000ms) {
        for (auto waited = 0ms; !done(); waited += 1000ms) {
            if (waited >= limit)
                return false;

            pass(1000ms);
        }

        return true;
    }

    /// The root holds every record player `i` made and has acknowledged it, and its actual view is the player's state.
    bool agreed(std::size_t i) {
        const auto& records = run(i).records();
        return records.acked() == records.made() && views(i).admitted == records.made() &&
               views(i).views->actual() == run(i).local()->state();
    }

    std::uint32_t verdicts(std::size_t i, tet::partial::DeviceViews::Verdict verdict) {
        return views(i).verdicts[static_cast<std::size_t>(verdict)];
    }
};

using Verdict = tet::partial::DeviceViews::Verdict;

/// The house's lights as `i` heard them published, with the owner's game time when it published them.
std::optional<bayou::PublicationTraffic::Value> lights(Field& field, std::size_t i) {
    return field.run(i).publications().global(field.owner(Root), 0x1'0000 + 1);
}

void final_effects(const std::vector<std::uint8_t>& package) {
    Field field(package);
    field.open();

    // The root publishes the house's lights; a player records them, as heard, with each bust.
    // Republished every refresh, each time with the owner's game time then.
    require(field.settle([&] { return lights(field, Ann) && lights(field, Ann)->value == 1 && lights(field, Ann)->time; }),
            "a global value carries the owner's game time at publishing");
    require(field.input(Ann, "bust"), "a bust with the lights on");
    require(field.settle([&] { return field.agreed(Ann); }), "the root holds it");
    require(field.root(Ann, Ecto) == 1 && field.root(Ann, Score, true) == 1, "the bust counts for the team");
    require(field.verdicts(Ann, Verdict::Applied) == 1, "applied");

    // Ann is out of reach when the house switches the lights off; she still sees them on and busts.
    field.away(Ann);
    field.pass(2000ms);
    require(field.input(Root, "off"), "the house switches the lights off");
    field.pass(2000ms);
    require(field.input(Ann, "bust"), "Ann busts with the lights she heard");
    require(field.value(Ann, Ecto) == 2 && field.value(Ann, Score) == 2, "on her device the bust is whole");

    // Ben heard the lights go off: his guard fails on his device, and nothing is made.
    require(field.settle([&] { return lights(field, Ben) && lights(field, Ben)->value == 0; }), "Ben heard them go off");
    require(!field.input(Ben, "bust"), "a bust with the lights off is refused on the device");

    // A power cut before her bust went out: it is in her journal, unsynced, and goes out after it.
    field.restart(Ann);
    field.pass(2000ms);
    require(field.value(Ann, Ecto) == 2 && field.value(Ann, Score) == 2, "her journal replays the bust");

    // Back in reach, the root judges Ann's bust against the house's committed lights: off. The actual view keeps the
    // final part (the ectoplasm); the should view drops the tentative one (the score) and runs the merge action (a late
    // bust). Ann adopts the committed values from the root's publication.
    field.near(Ann);
    require(field.settle([&] { return field.agreed(Ann) && field.value(Ann, Late) == 1; }),
            "the root holds the late bust and Ann adopts its committed values");
    require(field.root(Ann, Ecto) == 2 && field.value(Ann, Ecto) == 2, "the ectoplasm is final");
    require(field.root(Ann, Score, true) == 1 && field.value(Ann, Score) == 1, "the score of the late bust is dropped");
    require(field.root(Ann, Late, true) == 1, "the merge action counts it as late");
    require(field.verdicts(Ann, Verdict::Dropped) == 1, "one bust dropped");

    // A restarted root rebuilds both views from its archive, verdicts included.
    const auto actual = field.views(Ann).views->actual();
    const auto should = field.views(Ann).views->should();
    const auto admitted = field.views(Ann).admitted;
    field.restart(Root);
    field.pass(3000ms);
    require(admitted > 0 && field.views(Ann).admitted >= admitted && field.views(Ann).views->actual() == actual &&
                field.views(Ann).views->should() == should && field.verdicts(Ann, Verdict::Dropped) == 1,
            "the restarted root replays its archive to the same views");

    // Under remoteReconciliation "never" nothing of the root's writes a device's state.
    field.pass(3000ms);
    require(field.value(Ann, Ecto) == 2 && field.agreed(Ann), "the player's state stays its own");
    std::cout << "local effects are final: ecto " << field.root(Ann, Ecto) << ", score " << field.root(Ann, Score, true)
              << ", late " << field.root(Ann, Late, true) << "\n";
}

/**
 * In the pausable game a bust made during a pause the player did not hear is skipped in the should view, by the
 * session clock its record holds; the root writes no device's state, paused or not; pause corrections are to come.
 */
void pausable(const std::vector<std::uint8_t>& package) {
    Field field(package);
    field.open();
    require(field.settle([&] { return lights(field, Ann) && lights(field, Ann)->value == 1; }), "Ann heard the lights");
    require(field.input(Ann, "bust"), "a bust");
    require(field.settle([&] { return field.agreed(Ann); }), "the root holds it");

    field.away(Ann);
    field.pass(2000ms);
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.pause(local); });
    field.pass(2000ms);
    require(field.input(Ann, "bust"), "Ann has not heard the pause and busts");

    field.near(Ann);
    require(field.settle([&] { return field.agreed(Ann); }), "the root holds the bust");
    require(field.verdicts(Ann, Verdict::Skipped) == 1, "made in the pause, it is skipped");
    require(field.root(Ann, Ecto) == 2 && field.root(Ann, Score, true) == 1, "its local part stays, its score does not");
    require(field.value(Ann, Ecto) == 2, "the player's state stays its own");
    std::cout << "a pausable game: a bust in an unheard pause is skipped; the root writes no device's state\n";
}

/**
 * A full root warns when its journal (256 KiB here) cannot hold its members' records for the game's expected hours; it
 * checks when a run loads, so a restart after the players joined counts them.
 */
void expected_hours(const std::vector<std::uint8_t>& package) {
    const auto warning = [](const std::vector<std::uint8_t>& bytes) {
        Field field(bytes);
        field.open();
        field.restart(Root);
        field.pass(3000ms);
        return field.node(Root).warning();
    };
    require(warning(package).empty(), "two players for 8 hours fit");

    auto spec = decode_spec(package);
    spec.expected_hours = 12;
    require(warning(encode_package(spec)) == "the root's journal holds about 9 h of 2 devices' records, under the "
                                             "game's expected 12 h; a full journal stops the run",
            "not for 12");
    std::cout << "a full root checks its journal against the game's expected hours\n";
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: full_final_schwi_tests <bayou-js-dir>");
    final_effects(read_package(argv[1], "full-ghosts"));
    pausable(read_package(argv[1], "full-ghosts-paused"));
    expected_hours(read_package(argv[1], "full-ghosts"));
    std::cout << "Final local effects under a full root passed\n";
}
