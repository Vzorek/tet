// Every field has one writer, its own device (docs/full-root.md), through Node over the Schwi radio: the
// lights-score example, whose `lights` the organizer switches on the root, and two player devices,
// in the default mode: each device plays its class in `LocalPlay` and sends every record to the root, which keeps its
// view of each (`RootViews`). A bust reads the lights as the player's device shows them,
// and that read is a fact: a player out of reach busts after the organizer switched
// the lights off, and the root keeps the bust whole, as the player does. Also: a bust made in a pause the player did
// not hear is kept, the root rebuilds its views after a restart, and a device's records made before a power cut go out
// after it. While running the root writes no device's state under corrections "pausedCorrectionsOnly"; while paused the
// organizer may correct one: delivered while paused, not applied by a device that did not hear
// the pause, sent until delivered, kept across a root restart, undelivered at resume. Under "liveCorrections"
// (lights-score-live) the organizer corrects at any time, and a late event's merge runs on its device. The root checks the
// game's invariants (full-invariants): raised and cleared as play goes on, again after a restart, and warned of before
// a correction is issued. A device out of the root's reach sends its records and hears their acks through another that
// walks between them, playing or only relaying (docs/radio.md). A player's call is a request, which the root decides
// as the record arrives.
#include "support/recording_hardware.hpp"
#include "support/rendered.hpp"
#include "support/runtime_packages.hpp"
#include "support/schwi_common.hpp"

#include <algorithm>
#include <chrono>
#include <functional>
#include <iostream>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

namespace tet = bricks::tet;
namespace bayou = tet::bayou;
using namespace tet::test;

enum : std::size_t { Root, Ann, Ben, Cat };

/// The player class's state words, its fields in name order.
enum : std::size_t { Ecto, Score };

constexpr std::uint64_t mac(std::size_t index) {
    return 0x02'00'00'00'00'00ULL + index + 1;
}

struct Act {
    std::function<void(std::uint64_t local_ms)> run;
};

struct Resident {
    std::size_t index;
    std::string class_name; ///< The class it declares; empty for a device outside the game.
    std::uint64_t skew;
    std::chrono::milliseconds booted{0};
    std::chrono::milliseconds now{0};
    esp_partition_t journal{64 * 4096};
    bricks::tet::MemoryFileStore library_files{64 * 4096};
    std::mt19937_64 random;
    std::unique_ptr<MeshNetwork> network;
    std::unique_ptr<tet::test::Node> node;
    std::optional<std::size_t> deaf_to; ///< The resident whose frames it does not hear.

    Resident(std::size_t i, std::string plays)
        : index(i), class_name(std::move(plays)), skew(1000 + 333'333 * i), random(i) {
        boot();
    }

    /// Starts the node again on its storage, as after a power cut.
    void boot() {
        node.reset();
        network = std::make_unique<MeshNetwork>(mac(index), [this] { return local(); });
        node = std::make_unique<tet::test::Node>(
            tet::test::Node::Storage{.journal = &journal, .library = &library_files},
            mac(index), "generic", class_name, MeshNetwork::payload_bytes, index == Root, [this] { return random(); },
            tet::RootType::Full);
        network->serve(*node);
        network->receive = [this](const bricks::disnet::mesh::Received& message) {
            if (!deaf_to || message.id.origin != station(mac(*deaf_to)))
                node->receive(message);
        };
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
    std::uint16_t setup = 1;

    explicit Field(const std::vector<std::uint8_t>& package, const std::string& ben = "player",
                   std::size_t count = 3, const std::string& plays = "player") {
        const auto type = sim.add_device_class(
            [ben, plays, index = std::size_t{0}]() mutable {
                const auto i = index++;
                return State{.resident = std::make_unique<Resident>(i, i == Ben ? ben : plays)};
            },
            schwi::on<Act>([](schwi::Context& ctx, State& state, const Act& act) {
                bind(ctx, *state.resident);
                act.run(state.resident->local());
            }),
            schwi::on<schwi::PacketReceived>([](schwi::Context& ctx, State& state, const schwi::PacketReceived& event) {
                bind(ctx, *state.resident);
                state.resident->network->heard(mac(event.source.value), event.payload);
            }));

        for (std::size_t i = 0; i < count; ++i) {
            nodes.push_back(sim.add_device(type));
            near(i);
        }

        const auto index = tet::decode_package_index(package);
        const tet::Setup plan{.number = 1, .name = "lights-score", .game = index.name};

        for (std::size_t i = 0; i < count; ++i)
            node(i).library().put(package);

        node(Root).library().put(tet::encode(plan));
    }

    static void bind(schwi::Context& ctx, Resident& resident) {
        resident.now = std::chrono::duration_cast<std::chrono::milliseconds>(ctx.now().time_since_epoch());
        resident.network->bind(ctx);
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
        place(i, 1000.0);
    }

    void place(std::size_t i, double x) {
        sim.set_position(nodes[i], {.x = x, .y = 0.0});
    }

    void act(std::size_t i, std::function<void(tet::test::Node&, std::uint64_t)> action) {
        now += 5ms;
        sim.at(now, nodes[i], Act{.run = [this, i, action](std::uint64_t local) { action(node(i), local); }});
        sim.run_until(schwi::Simulation::TimePoint{now});
    }

    void pass(std::chrono::milliseconds duration) {
        for (const auto end = now + duration; now < end; now += 20ms) {
            for (std::size_t i = 0; i < nodes.size(); ++i)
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

    const tet::test::Node::PartialSession& run(std::size_t i) {
        const auto* out = node(i).partial();
        require(out != nullptr, "the game with a full root plays as a partial session");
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

    /// Value `index` of the root's view of player `i`.
    std::uint64_t root(std::size_t i, std::size_t index) {
        return run(i).game()->value(views(i).view->actual(), index);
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
               views(i).view->actual() == run(i).local()->state();
    }
};

/// The lights as `i` shows them.
std::optional<std::int32_t> lights(Field& field, std::size_t i) {
    const auto* local = field.run(i).local();
    return local && local->shared() ? std::optional(local->shared()->shown(0)) : std::nullopt;
}

void final_effects(const std::vector<std::uint8_t>& package) {
    Field field(package);
    field.open();

    // A player records the lights, as its device shows them, with each bust.
    require(field.settle([&] { return lights(field, Ann) == 1; }), "Ann sees the lights on");
    require(field.input(Ann, "bust"), "a bust with the lights on");
    require(field.settle([&] { return field.agreed(Ann); }), "the root holds it");
    require(field.root(Ann, Ecto) == 1 && field.root(Ann, Score) == 1, "the bust counts for the team");

    // Ann is out of reach when the organizer switches the lights off; she still sees them on and busts.
    field.away(Ann);
    field.pass(2000ms);
    require(field.input(Root, "off"), "the organizer switches the lights off");
    field.pass(2000ms);
    require(field.input(Ann, "bust"), "Ann busts with the lights she heard");
    require(field.value(Ann, Ecto) == 2 && field.value(Ann, Score) == 2, "on her device the bust is whole");

    // Ben heard the lights go off: his guard fails on his device, and nothing is made.
    require(field.settle([&] { return lights(field, Ben) == 0; }), "Ben heard them go off");
    require(!field.input(Ben, "bust"), "a bust with the lights off is refused on the device");

    // A power cut before her bust went out: it is in her journal, unsynced, and goes out after it.
    field.restart(Ann);
    field.pass(2000ms);
    require(field.value(Ann, Ecto) == 2 && field.value(Ann, Score) == 2, "her journal replays the bust");

    // Back in reach, the root keeps Ann's bust as she made it: she read the lights on, and that read is a fact. The
    // root never judges an event; its view of Ann is her state, and it publishes her score.
    field.near(Ann);
    require(field.settle([&] { return field.agreed(Ann); }), "the root holds the bust");
    require(field.root(Ann, Ecto) == 2 && field.root(Ann, Score) == 2, "the bust counts whole");

    require(field.settle([&] {
        const auto heard =
            field.run(Ben).publications().global(field.owner(Ann), field.run(Ann).game()->field(Score).code);
        return heard && heard->value == 2;
    }),
            "Ben hears Ann's score published");

    // A restarted root rebuilds its views from its archive.
    const auto actual = field.views(Ann).view->actual();
    const auto admitted = field.views(Ann).admitted;
    field.restart(Root);
    field.pass(3000ms);
    require(admitted > 0 && field.views(Ann).admitted >= admitted && field.views(Ann).view->actual() == actual,
            "the restarted root replays its archive to the same view");
    require(field.run(Root).root()->_boot_passes == 1,
            "a game with no late setting boots reading the journal once, looking for no device's U");
    // Nothing of the root's writes a device's state.
    field.pass(3000ms);
    require(field.value(Ann, Score) == 2 && field.agreed(Ann), "the player's state stays its own");
    std::cout << "one writer per field: ecto " << field.root(Ann, Ecto) << ", score " << field.root(Ann, Score) << "\n";
}

/**
 * A request under a full root (docs/full-root.md): the device records it with its event and sends it with its records;
 * the root runs the request's rule when it archives the record, against its own state at that time, and journals what
 * the rule did. A restarted root replays that and does not run the rule again.
 */
void requests(const std::vector<std::uint8_t>& package) {
    Field field(package);
    field.open();
    const auto calls = [&] { return field.run(Root).root()->value(0); };

    require(field.input(Ann, "call"), "Ann calls");
    require(field.settle([&] { return field.agreed(Ann) && calls() == 1; }), "the root counts the call");

    // Out of reach, the calls wait in Ann's records; the root decides each as it arrives, in her order.
    field.away(Ann);
    field.pass(2000ms);
    for (int i = 0; i < 3; ++i)
        require(field.input(Ann, "call"), "Ann calls out of reach");
    field.pass(2000ms);
    require(calls() == 1, "the root has not heard them");
    require(field.input(Ben, "call"), "Ben calls");
    require(field.settle([&] { return field.agreed(Ben) && calls() == 2; }), "Ben's call counts");

    field.near(Ann);
    require(field.settle([&] { return field.agreed(Ann); }), "the root holds Ann's records");
    field.pass(2000ms);
    require(calls() == 3, "the rule refuses the calls past three, at the root");

    field.restart(Root);
    field.pass(3000ms);
    require(calls() == 3, "the restarted root replays what the rules did and runs none again");
    std::cout << "requests under a full root: " << calls() << " calls counted\n";
}

/**
 * A bust made during a pause the player did not hear is kept: the root never skips an event. The
 * root writes no device's state, paused or not, unless the organizer corrects it (`corrections`).
 */
void unheard_pause(const std::vector<std::uint8_t>& package) {
    Field field(package);
    field.open();
    require(field.settle([&] { return lights(field, Ann) == 1; }), "Ann heard the lights");
    require(field.input(Ann, "bust"), "a bust");
    require(field.settle([&] { return field.agreed(Ann); }), "the root holds it");

    field.away(Ann);
    field.pass(2000ms);
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.pause(local); });
    field.pass(2000ms);
    require(field.input(Ann, "bust"), "Ann has not heard the pause and busts");

    field.near(Ann);
    require(field.settle([&] { return field.agreed(Ann); }), "the root holds the bust");
    require(field.root(Ann, Ecto) == 2 && field.root(Ann, Score) == 2, "made in the pause, it is kept whole");
    require(field.value(Ann, Ecto) == 2, "the player's state stays its own");

    std::cout << "a bust in an unheard pause is kept; the root writes no device's state\n";
}

/// `package` with what a device does with a pause it hears late (docs/sessions.md#late-entries): the package's pause
/// byte, after its kind, format version, name and revision, holds it in bits 3 and 4.
std::vector<std::uint8_t> late_pause(std::vector<std::uint8_t> package, tet::Late late) {
    const auto name = std::size_t{package[3]} | std::size_t{package[4]} << 8;
    auto& pause = package.at(1 + 2 + 2 + name + 4);
    pause = static_cast<std::uint8_t>((pause & 0xe7) | static_cast<std::uint8_t>(late) << 3);
    return package;
}

/// Whether `i` has heard that the session is paused.
bool heard_pause(Field& field, std::size_t i) {
    return !field.node(i).device().state().timeline.running();
}

/**
 * A pause heard late, placed at its time (docs/sessions.md#late-entries): a bust made in a pause the player did not hear
 * is undone once she hears it, on her device and in the root's view of her, also after either restarts.
 */
void late_pause_undone(const std::vector<std::uint8_t>& package) {
    Field field(late_pause(package, tet::Late::AtItsTime));
    field.open();
    require(field.settle([&] { return lights(field, Ann) == 1; }), "Ann heard the lights");
    require(field.input(Ann, "bust"), "a bust");
    require(field.settle([&] { return field.agreed(Ann); }), "the root holds it");

    field.away(Ann);
    field.pass(2000ms);
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.pause(local); });
    field.pass(3000ms);
    require(field.input(Ann, "bust"), "Ann has not heard the pause and busts");
    require(field.value(Ann, Ecto) == 2, "on her device the bust counts until she hears");

    field.near(Ann);
    require(field.settle([&] { return heard_pause(field, Ann) && field.agreed(Ann) && field.value(Ann, Ecto) == 1; }),
            "once she hears the pause, the bust made in it is undone, and the root agrees");
    require(field.value(Ann, Score) == 1 && field.root(Ann, Score) == 1, "her score too");

    field.restart(Ann);
    field.pass(2000ms);
    require(field.value(Ann, Ecto) == 1, "her journal rebuilds the same after a power cut");
    field.restart(Root);
    field.pass(3000ms);
    require(field.root(Ann, Ecto) == 1 && field.root(Ann, Score) == 1, "the restarted root rebuilds the same");
    require(field.run(Root).root()->_boot_passes == 2, "after a pass that finds the devices with a U");
    require(field.settle([&] { return field.agreed(Ann); }), "and still agrees with her");
    std::cout << "a bust in a pause heard late is undone\n";
}

/**
 * Under "atItsTimeIfAlone" a pause heard late is placed at its time only if nothing in it involved another: a bust alone
 * is undone; a bust and a call to the root in it both count.
 */
void late_pause_if_alone(const std::vector<std::uint8_t>& package) {
    Field field(late_pause(package, tet::Late::AtItsTimeIfAlone));
    field.open();
    const auto calls = [&] { return field.run(Root).root()->value(0); };
    require(field.settle([&] { return lights(field, Ann) == 1 && lights(field, Ben) == 1; }), "both heard the lights");

    field.away(Ann);
    field.away(Ben);
    field.place(Ben, 2000.0);
    field.pass(2000ms);
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.pause(local); });
    field.pass(3000ms);
    require(field.input(Ann, "bust"), "Ann busts alone in the pause");
    require(field.input(Ben, "bust") && field.input(Ben, "call"), "Ben busts and calls the root in it");

    field.near(Ann);
    field.near(Ben);
    require(field.settle([&] {
        return heard_pause(field, Ann) && heard_pause(field, Ben) && field.agreed(Ann) && field.agreed(Ben) &&
               field.value(Ann, Ecto) == 0;
    }),
            "both hear the pause, and Ann's bust alone is undone");
    require(field.value(Ben, Ecto) == 1 && field.root(Ben, Ecto) == 1, "Ben's call involved the root: all of it counts");
    field.pass(2000ms);
    require(calls() == 1, "the root counted the call");
    std::cout << "under atItsTimeIfAlone a pause with a call counts whole\n";
}

/**
 * Under "atItsTime" a pause heard late undoes the device's own events in it, and what involved another stays, replayed
 * in place: a call to the root between two busts.
 */
void late_pause_keeps_interactions(const std::vector<std::uint8_t>& package) {
    Field field(late_pause(package, tet::Late::AtItsTime));
    field.open();
    const auto calls = [&] { return field.run(Root).root()->value(0); };
    require(field.settle([&] { return lights(field, Ann) == 1; }), "Ann heard the lights");

    field.away(Ann);
    field.pass(2000ms);
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.pause(local); });
    field.pass(3000ms);
    require(field.input(Ann, "bust") && field.input(Ann, "call") && field.input(Ann, "bust"), "Ann busts, calls, busts");
    require(field.value(Ann, Ecto) == 2, "both busts count until she hears");

    field.near(Ann);
    require(field.settle([&] { return heard_pause(field, Ann) && field.agreed(Ann) && field.value(Ann, Ecto) == 0; }),
            "her busts are undone, and the root agrees");
    field.pass(2000ms);
    require(calls() == 1, "her call stays");
    std::cout << "under atItsTime the busts are undone and the call stays\n";
}

/// The late-storm farm's state words, its fields in name order.
enum : std::size_t { Grain, Stormy };

/**
 * A timeline event heard late, placed at its time, under a partial root (docs/sessions.md#late-entries): a farm out of
 * reach grows grain through a storm it has not heard of; once it hears, its ticks after the storm's time no longer
 * apply, and its grain is what it was then.
 */
void late_storm(const std::vector<std::uint8_t>& package) {
    Field field(package, "farm", 3, "farm");
    field.open();
    field.pass(3000ms);
    require(field.value(Ann, Grain) >= 2, "the farm grows");

    field.away(Ann);
    field.pass(2000ms);
    std::uint64_t then = 0;
    require(field.input(Root, "storm"), "the organizer starts a storm");
    then = field.value(Ann, Grain);
    field.pass(5000ms);
    require(field.value(Ann, Grain) >= then + 4, "Ann, out of reach, grows on");

    field.near(Ann);
    require(field.settle([&] { return field.value(Ann, Stormy) == 1; }), "Ann hears of the storm");
    const auto grain = field.value(Ann, Grain);
    require(grain + 1 >= then && grain <= then + 1, "her ticks since the storm's time are undone");
    field.pass(3000ms);
    require(field.value(Ann, Grain) == grain, "and she grows nothing in the storm");

    field.restart(Ann);
    field.pass(2000ms);
    require(field.value(Ann, Grain) == grain && field.value(Ann, Stormy) == 1, "her journal rebuilds the same");
    std::cout << "a storm heard late: grain " << grain << " of " << then << " when it began\n";
}

/**
 * A pause and a timeline event heard late together, in one rebuild by their time: a harvest before the storm counts;
 * ticks after it no longer apply; a harvest in the pause after it is undone.
 */
void late_storm_and_pause(const std::vector<std::uint8_t>& package) {
    Field field(package, "farm", 3, "farm");
    field.open();
    field.pass(2000ms);

    field.away(Ann);
    field.pass(2000ms);
    require(field.input(Ann, "harvest"), "Ann harvests before the storm");
    field.pass(1000ms);
    require(field.input(Root, "storm"), "the organizer starts a storm");
    const auto then = field.value(Ann, Grain);
    field.pass(3000ms);
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.pause(local); });
    field.pass(3000ms);
    require(field.input(Ann, "harvest"), "Ann harvests in the pause she has not heard of");

    field.near(Ann);
    require(field.settle([&] { return heard_pause(field, Ann) && field.value(Ann, Stormy) == 1; }),
            "Ann hears of both");
    field.pass(2000ms);
    const auto grain = field.value(Ann, Grain);
    require(grain + 1 >= then && grain <= then + 1, "only what came before the storm counts");
    std::cout << "a storm and a pause heard late: grain " << grain << " of " << then << "\n";
}

/// The lasting-storm farm's state words, its fields in name order.
enum : std::size_t { StormEnds, FogEnds, Crop, Rings, StormStarts };

/// The newest timeline event the root sent, not one prepared ahead: its index in the timeline.
std::size_t newest_event(Field& field) {
    const auto& entries = field.node(Root).device().state().timeline._entries;

    for (auto i = entries.size(); i-- > 0;) {
        if (entries[i].game() && !entries[i].prepared())
            return i;
    }

    throw std::runtime_error("no timeline event");
}

/// The organizer's `end <n>` on the root's console.
void change_end(Field& field, std::size_t entry, tet::test::Node::EndChange change) {
    field.act(Root, [&](tet::test::Node& n, std::uint64_t local) { n.end(entry, change, local); });
}

/// Whether the organizer's `end <n>` is refused.
bool end_refused(Field& field, std::size_t entry) {
    bool refused = false;
    field.act(Root, [&](tet::test::Node& n, std::uint64_t local) {
        try {
            n.end(entry, {}, local);
        } catch (const std::runtime_error&) {
            refused = true;
        }
    });
    return refused;
}

/// Both farms show `starts` storm starts and `ends` storm ends.
bool storms(Field& field, std::uint64_t starts, std::uint64_t ends) {
    return field.value(Ann, StormStarts) == starts && field.value(Ann, StormEnds) == ends &&
           field.value(Ben, StormStarts) == starts && field.value(Ben, StormEnds) == ends;
}

/**
 * Lasting timeline events (docs/sessions.md#lasting-events), on the lasting-storm fixture: a storm starts and ends on
 * every farm by its own clock, each reaction once; the root refuses a second one in the zone while one lasts; the
 * organizer ends one sooner, or makes it longer, also for a farm out of reach, whose clock ends it then; a storm heard
 * late is placed at its time, its end too; a fog heard late is applied when heard; a reboot keeps a storm underway and
 * ends it once; and the schedule's prepared storm starts and ends on a farm out of reach.
 */
void lasting_storms(const std::vector<std::uint8_t>& package) {
    Field field(package, "farm", 3, "farm");
    field.open();

    // A storm of 5 s: both farms start it, grow nothing in it, and end it by their clocks, once.
    require(!field.input(Ann, "harvest"), "no harvest without a storm (active)");
    require(field.input(Root, "storm"), "the organizer sends a storm");
    require(!field.input(Root, "storm"), "a second storm in the zone is refused while one lasts (inactive)");
    require(field.settle([&] { return storms(field, 1, 0); }, 3000ms), "both farms start it");
    require(field.input(Ann, "harvest"), "a harvest in the storm (active)");
    const auto crop = field.value(Ann, Crop);
    field.pass(2000ms);
    require(field.value(Ann, Crop) == crop, "no grain grows in the storm");
    require(field.settle([&] { return storms(field, 1, 1); }, 5000ms), "both farms end it by their clocks");
    field.pass(6000ms);
    require(storms(field, 1, 1) && field.value(Ann, Crop) >= crop + 4, "each end once, and the grain grows again");
    require(end_refused(field, newest_event(field)), "an ended storm's end does not change");

    // A storm of 20 s, ended at once.
    require(field.input(Root, "longStorm"), "a storm of 20 s");
    require(field.settle([&] { return storms(field, 2, 1); }, 3000ms), "it starts");
    field.pass(2000ms);
    change_end(field, newest_event(field), {});
    require(field.settle([&] { return storms(field, 2, 2); }, 3000ms), "the organizer's end ends it on both");
    field.pass(20'000ms);
    require(storms(field, 2, 2), "and not again at its first end");

    // A storm made 10 s longer; Ann, out of reach, ends it by her clock at its new end.
    require(field.input(Root, "storm"), "a storm of 5 s");
    require(field.settle([&] { return storms(field, 3, 2); }, 3000ms), "it starts");
    change_end(field, newest_event(field), {.how = tet::test::Node::EndChange::How::Extend, .seconds = 10});
    field.pass(1000ms);
    field.away(Ann);
    field.pass(6000ms);
    require(field.value(Ann, StormEnds) == 2 && field.value(Ben, StormEnds) == 2, "not at its first end");
    require(field.settle([&] { return field.value(Ann, StormEnds) == 3; }, 12'000ms),
            "Ann, out of reach, ends it by her own clock");
    require(storms(field, 3, 3), "Ben too");
    field.near(Ann);
    field.pass(2000ms);

    // A storm made longer while Ann is out of reach: her clock ends it at its first end; when she hears the change, the
    // end moves to its new time, by a rebuild, and she ends it once.
    require(field.input(Root, "storm"), "a storm of 5 s");
    require(field.settle([&] { return storms(field, 4, 3); }, 3000ms), "it starts");
    field.away(Ann);
    field.pass(1000ms);
    change_end(field, newest_event(field), {.how = tet::test::Node::EndChange::How::Length, .seconds = 12});
    require(field.settle([&] { return field.value(Ann, StormEnds) == 4; }, 6000ms), "Ann ends it at its first end");
    field.near(Ann);
    require(field.settle([&] { return storms(field, 4, 4); }, 12'000ms), "Ben ends it at its new end");
    field.pass(3000ms);
    require(storms(field, 4, 4), "Ann, having heard the change, still ended it once");
    std::cout << "lasting storms: an end changed out of reach, " << field.value(Ann, StormEnds) << " ends on Ann\n";

    // A storm Ann hears late: her ticks in it are undone, those after its end kept.
    field.away(Ann);
    field.pass(2000ms);
    const auto then = field.value(Ann, Crop);
    require(field.input(Root, "storm"), "a storm Ann does not hear");
    field.pass(9000ms);
    require(field.value(Ann, Crop) >= then + 8, "Ann grows on, out of reach");
    field.near(Ann);
    require(field.settle([&] { return storms(field, 5, 5); }, 10'000ms), "Ann starts and ends it when she hears");
    const auto late = field.value(Ann, Crop);
    require(late + 6 >= then + 9 && late <= then + 5, "her ticks in the storm are undone, those after it kept");

    // A fog Ann hears late is applied when heard: it lasts on her clock from its time, so it has ended.
    field.away(Ann);
    field.pass(1000ms);
    require(field.input(Root, "fog"), "a fog");
    field.pass(5000ms);
    field.near(Ann);
    require(field.settle([&] { return field.value(Ann, FogEnds) == 1 && field.value(Ben, FogEnds) == 1; }, 10'000ms),
            "the fog ends on both, once");

    // A reboot in a storm keeps it underway, and ends it once.
    require(field.input(Root, "storm"), "a storm");
    require(field.settle([&] { return storms(field, 6, 5); }, 3000ms), "it starts");
    field.restart(Ann);
    field.pass(1000ms);
    require(field.value(Ann, StormStarts) == 6 && field.value(Ann, StormEnds) == 5, "Ann's journal replays it underway");
    require(field.settle([&] { return storms(field, 6, 6); }, 8000ms), "and her clock ends it");
    field.restart(Ann);
    field.pass(2000ms);
    require(storms(field, 6, 6), "a reboot replays each start and end once");

    // The schedule's storm in zone 1 at game time 300 s, prepared: Ann, out of reach since before it, starts and ends
    // it by her own clock.
    field.away(Ann);
    require(field.settle([&] { return field.value(Ben, StormStarts) == 7; }, 300'000ms), "the prepared storm starts");
    require(field.value(Ann, StormStarts) == 7, "on Ann too, out of reach");
    require(field.settle([&] { return field.value(Ann, StormEnds) == 7 && field.value(Ben, StormEnds) == 7; }, 5000ms),
            "and ends by her clock");

    // The schedule's bell at 320 s, prepared too, though it does not last: Ann, still out of reach, rings it then.
    require(field.value(Ann, Rings) == 0, "no bell before its time");
    require(field.settle([&] { return field.value(Ann, Rings) == 2 && field.value(Ben, Rings) == 2; }, 30'000ms),
            "the prepared bell rings on Ann out of reach, and on Ben");
    field.restart(Ann);
    field.pass(2000ms);
    require(field.value(Ann, Rings) == 2, "once, also after a reboot");
    std::cout << "lasting storms: start, end, early end, extension, late, reboot and prepared, each once; a prepared bell\n";
}

using Status = tet::partial::Corrections::Status;
using Write = tet::partial::Correction::Write;

/// The status of the root's correction `number`.
Status status(Field& field, std::uint32_t number) {
    const auto& corrections = field.run(Root).root()->corrections();

    for (const auto& entry : corrections.entries()) {
        if (entry.correction.number == number)
            return corrections.status(entry);
    }

    throw std::runtime_error("no such correction");
}

/// The organizer corrects device `i`; returns the correction's number, or 0 and `refused` says why.
std::uint32_t correct(Field& field, std::size_t i, const std::vector<Write>& writes, std::string* refused = nullptr) {
    std::uint32_t out = 0;
    field.act(Root, [&](tet::test::Node& n, std::uint64_t local) {
        try {
            out = n.correct(mac(i), writes, local);
        } catch (const std::invalid_argument& error) {
            require(refused != nullptr, error.what());
            *refused = error.what();
        }
    });
    return out;
}

/// A write of player field `index`.
Write write(Field& field, std::size_t index, std::uint64_t value) {
    return {.code = field.run(Ann).game()->field(index).code, .value = value};
}

/**
 * Pause corrections (docs/full-root.md): the organizer's absolute values for one
 * device, delivered while paused and applied by the root's views as by the device.
 */
void corrections(const std::vector<std::uint8_t>& package) {
    Field field(package);
    field.open();
    require(field.settle([&] { return lights(field, Ann) == 1; }), "Ann heard the lights");
    require(field.input(Ann, "bust"), "a bust");
    require(field.settle([&] { return field.agreed(Ann); }), "the root holds it");

    std::string refused;
    require(correct(field, Ann, {write(field, Ecto, 5)}, &refused) == 0 &&
                refused == "a device is corrected only while the session is paused",
            "a running game is not corrected");

    // Ben is out of reach when the root pauses the session.
    field.away(Ben);
    field.pass(2000ms);
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.pause(local); });
    field.pass(2000ms);

    // Ann's final ectoplasm and tentative score, set absolute; the root's views apply her `X` as she did.
    const auto first = correct(field, Ann, {write(field, Ecto, 5), write(field, Score, 7)});
    require(field.settle([&] { return status(field, first) == Status::Delivered && field.agreed(Ann); }, 20'000ms),
            "delivered: Ann's X record reached the root");
    require(field.value(Ann, Ecto) == 5 && field.value(Ann, Score) == 7, "applied on her device");
    require(field.root(Ann, Ecto) == 5 && field.root(Ann, Score) == 7, "and in the root's view");
    require(field.run(Ann).local()->corrected() == first, "her play notes it");
    field.restart(Ann);
    field.pass(2000ms);
    require(field.value(Ann, Ecto) == 5 && field.run(Ann).local()->corrected() == first && field.agreed(Ann),
            "her journal replays the correction after a power cut");

    // Ben did not hear the pause: the root sends his correction every second, and a frame that reaches him anyway is
    // not applied.
    const auto second = correct(field, Ben, {write(field, Ecto, 3)});
    const auto sent = field.run(Root).root()->corrections()._sent;
    field.pass(3000ms);
    require(field.run(Root).root()->corrections()._sent >= sent + 2, "sent again every second while undelivered");
    std::vector<std::uint8_t> frame(tet::frame_bytes);
    const tet::partial::CorrectionFrame lost{
        .session = static_cast<std::uint32_t>(field.node(Root).device().state().session),
        .corrections = {field.run(Root).root()->corrections().entries().back().correction}};
    frame.resize(*lost.write(frame));
    field.act(Ben, [&](tet::test::Node& n, std::uint64_t local) { n.receive(mac(Root), frame, local); });
    require(field.value(Ben, Ecto) == 0 && field.run(Ben).local()->corrected() == 0,
            "a device that did not hear the pause does not apply it");

    // A restarted root keeps its pending correction; back in reach, Ben hears the pause and then the correction.
    field.restart(Root);
    field.pass(3000ms);
    require(status(field, second) == Status::Pending, "a restarted root keeps its pending correction");
    field.near(Ben);
    require(field.settle([&] { return status(field, second) == Status::Delivered && field.agreed(Ben); }, 30'000ms),
            "Ben's correction delivered after the root's restart");
    require(field.value(Ben, Ecto) == 3 && field.root(Ben, Ecto) == 3, "applied on Ben's device and the root's view");

    // Ben is out of reach until after the resume, so his next correction is undelivered.
    field.away(Ben);
    field.pass(2000ms);
    const auto missed = correct(field, Ben, {write(field, Ecto, 4)});
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
    field.pass(1000ms);
    require(status(field, missed) == Status::Undelivered, "a resume ends Ben's pending correction undelivered");
    std::cout << "pause corrections: delivered while paused, sent until delivered, undelivered at resume\n";
}

/// lights-score-live's player state words, its fields in name order.
enum : std::size_t { LiveCarrying, LiveEcto, LiveReady, LiveScore, LiveSteps };

/**
 * Live corrections (docs/full-root.md#live-corrections): the same root and devices, but the organizer corrects at any
 * time, and a merge that takes the place of an event goes to its device, which runs it on its own state.
 */
void live_corrections(const std::vector<std::uint8_t>& package) {
    Field field(package);
    field.open();
    require(field.settle([&] { return lights(field, Ann) == 1; }), "Ann heard the lights");
    require(field.input(Ann, "bust") && field.value(Ann, LiveEcto) == 1 && field.value(Ann, LiveScore) == 1,
            "a bust, in the state words of the live game");

    // The organizer corrects Ann while the game runs; her device applies it at once, and the root's view as she did.
    // Records give way to values of the game, waiting up to a minute to fill a frame.
    const auto running = correct(field, Ann, {write(field, LiveEcto, 5)});
    require(running != 0, "a running game is corrected");
    require(field.settle([&] { return status(field, running) == Status::Delivered && field.agreed(Ann); }),
            "delivered while running");
    require(field.value(Ann, LiveEcto) == 5 && field.root(Ann, LiveEcto) == 5 && field.value(Ann, LiveScore) == 1,
            "applied on her device and in the root's view");

    // Values of the game and counts of devices work as in the default mode: a step adds to taps, a Sum that only grows
    // and is never tested, so an LVar (docs/state.md#how-a-value-is-kept), and a second player ready, who did not hear
    // of the first, is a conflict.
    require(field.run(Root).root()->order()->values().size() == 2, "lights and orb are shared values, taps is not");
    require(field.input(Ann, "step") && field.settle([&] { return field.run(Root).root()->lvar(0) == 1 && field.agreed(Ann); }),
            "the root joins the step's taps");
    field.away(Ben);
    field.pass(2000ms);
    require(field.input(Ann, "ready") && field.settle([&] { return field.agreed(Ann); }), "Ann is ready");
    require(field.input(Ben, "ready"), "Ben, who did not hear her, is ready too");
    field.near(Ben);
    require(field.settle([&] { return field.agreed(Ben) && field.run(Root).root()->order()->conflicts() == 1; }),
            "the root lists his ready as a conflict");

    // Ann and Ben, out of reach of each other and of the root, both grab the orb; Ann first.
    field.place(Ann, 1000.0);
    field.place(Ben, -1000.0);
    field.pass(2000ms);
    require(field.input(Ann, "grab") && field.value(Ann, LiveCarrying) == 1, "Ann grabs the orb");
    field.pass(1000ms);
    require(field.input(Ben, "grab") && field.value(Ben, LiveCarrying) == 1, "Ben, who did not hear her, too");

    // The root orders Ann's grab first: Ben's is late, and its merge puts the orb down on his device.
    field.near(Ann);
    require(field.settle([&] { return field.agreed(Ann); }), "the root holds Ann's grab");
    field.near(Ben);
    require(field.settle([&] { return field.value(Ben, LiveCarrying) == 0 && field.agreed(Ben); }),
            "the merge of Ben's late grab, run on his device");
    require(field.root(Ben, LiveCarrying) == 0 && field.value(Ann, LiveCarrying) == 1 && field.agreed(Ann),
            "the root's view runs it as he did; Ann keeps the orb");

    // A correction is pending until it arrives, across a pause and a resume.
    field.away(Ben);
    field.pass(2000ms);
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.pause(local); });
    field.pass(1000ms);
    const auto paused = correct(field, Ben, {write(field, LiveEcto, 3)});
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
    field.pass(2000ms);
    require(status(field, paused) == Status::Pending, "pending after the resume");
    field.near(Ben);
    require(field.settle([&] { return status(field, paused) == Status::Delivered && field.agreed(Ben); }),
            "delivered once Ben is back");
    require(field.value(Ben, LiveEcto) == 3 && field.value(Ben, LiveCarrying) == 0, "applied on his device");

    // A device away from the root plays on: hundreds of events, all kept and sent when it is back.
    field.away(Ann);
    field.pass(2000ms);

    for (int i = 0; i < 300; ++i)
        require(field.input(Ann, i % 2 == 0 ? "bust" : "reset"), "Ann plays on away from the root");

    require(field.value(Ann, LiveScore) == 151, "every bust counts on her device");
    field.near(Ann);
    // About 4 records a second, and the last frame, not full, waits up to Uplink::fill_ms to fill.
    require(field.settle([&] { return field.agreed(Ann); }, 180'000ms), "the root holds all of them");
    require(field.root(Ann, LiveScore) == 151, "and counts them");

    // A restarted root replays its journal, the merges included, to the same views.
    const auto ann = field.views(Ann).view->actual();
    const auto ben = field.views(Ben).view->actual();
    field.restart(Root);
    field.pass(3000ms);
    require(field.views(Ann).view->actual() == ann && field.views(Ben).view->actual() == ben,
            "the restarted root replays its journal to the same views");
    field.pass(10'000ms);
    require(field.value(Ben, LiveCarrying) == 0 && field.agreed(Ben) && field.agreed(Ann),
            "no merge is sent twice after the restart");
    std::cout << "live corrections: corrected while running, a Sum and a count of devices ordered, a late grab put "
                 "down by its merge on the device, pending across a pause, 300 events away from the root\n";
}

/**
 * Provisioning under "liveCorrections" (docs/sessions.md#provisioning): the organizer sets a device's values there too;
 * such a correction belongs to provisioning's phase, as under the default mode, and one made after it is live again.
 */
void live_corrections_in_provisioning(const std::vector<std::uint8_t>& package) {
    Field field(package);
    field.open();
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.pause(local); });
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.provision(true, local); });
    require(field.settle([&] { return field.node(Ann).provisioning(); }), "Ann hears of provisioning");

    const auto set = correct(field, Ann, {write(field, LiveEcto, 4)});
    const auto entry = [&](std::uint32_t number) {
        for (const auto& known : field.run(Root).root()->corrections().entries()) {
            if (known.correction.number == number)
                return known.correction;
        }

        throw std::runtime_error("no such correction");
    };
    require(entry(set).pause == field.node(Root).device().state().timeline.phase(), "it belongs to provisioning");
    require(field.settle([&] { return status(field, set) == Status::Delivered && field.agreed(Ann); }, 20'000ms),
            "delivered in provisioning");
    require(field.value(Ann, LiveEcto) == 4 && field.root(Ann, LiveEcto) == 4, "set on her device and in the root's view");

    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.provision(false, local); });
    const auto paused = correct(field, Ann, {write(field, LiveEcto, 2)});
    require(entry(paused).pause == tet::partial::Correction::live, "after provisioning a correction is live");
    std::cout << "live corrections in provisioning: tied to its phase\n";
}

/**
 * Provisioning (docs/sessions.md): from a pause, also before the first start, the organizer sets a device's values; a
 * correction belongs to its phase, so one made in the plain pause ends when provisioning begins, and the game starts
 * only once provisioning is left. The device shows its provisioning screen.
 */
void provisioning(const std::vector<std::uint8_t>& package) {
    Field field(package);
    field.open();
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.pause(local); });
    field.pass(2000ms);

    // Ben is out of reach: his correction of the plain pause is not delivered before provisioning begins.
    field.away(Ben);
    field.pass(2000ms);
    const auto missed = correct(field, Ben, {write(field, Ecto, 4)});
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.provision(true, local); });
    field.pass(1000ms);
    require(status(field, missed) == Status::Undelivered, "provisioning ends the pause's pending correction");
    require(field.settle([&] { return field.node(Ann).provisioning(); }), "Ann hears of provisioning");
    std::string screen;
    field.act(Ann, [&](tet::test::Node& n, std::uint64_t local) { screen = tet::test::render_text(n, local); });
    require(screen.starts_with("paused "), "the game's render decides what provisioning shows: this one, a pause");
    require(!field.input(Ann, "bust"), "no event in provisioning");
    const auto& timeline = field.node(Root).device().state().timeline;
    require(timeline._entries.back().type == tet::TimelineEntry::provision && timeline.provisioning(),
            "provisioning begins with an entry of the timeline");

    const auto set = correct(field, Ann, {write(field, Score, 9)});
    require(field.settle([&] { return status(field, set) == Status::Delivered && field.agreed(Ann); }, 20'000ms),
            "delivered in provisioning");
    require(field.value(Ann, Score) == 9 && field.root(Ann, Score) == 9, "set on her device and in the root's view");

    std::string refused;
    field.act(Root, [&](tet::test::Node& n, std::uint64_t local) {
        try {
            n.start(local);
        } catch (const std::runtime_error& error) {
            refused = error.what();
        }
    });
    require(refused == "leave provisioning first", "no start from provisioning");
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.provision(false, local); });
    require(!field.node(Root).provisioning() && !field.node(Root).device().active() &&
                timeline._entries.back().type == tet::TimelineEntry::provisioned,
            "back to the pause, with an entry of the timeline");
    require(field.settle([&] { return !field.node(Ann).provisioning(); }), "Ann hears of it");
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
    require(field.node(Root).device().active(), "and on from there");
    std::cout << "provisioning: a kind of pause, with its own corrections and screen\n";
}

/**
 * A full root warns when its journal (256 KiB here) cannot hold its members' records for the game's expected hours; it
 * checks when a session loads, so a restart after the players joined counts them.
 */
void expected_hours(const std::vector<std::uint8_t>& package) {
    const auto warning = [](const std::vector<std::uint8_t>& bytes) {
        Field field(bytes);
        field.open();
        field.restart(Root);
        field.pass(3000ms);
        return field.node(Root).warning();
    };
    auto spec = decode_spec(package);
    spec.expected_hours = 6;
    require(warning(encode_package(spec)).empty(), "two players for 6 hours fit");

    spec.expected_hours = 12;
    require(warning(encode_package(spec)) == "the root's journal holds about 7 h of 2 devices' records, under the "
                                             "game's expected 12 h; a full journal stops the session",
            "not for 12");
    std::cout << "a full root checks its journal against the game's expected hours\n";
}

using Violation = tet::partial::Invariants::Violation;
using Broken = std::vector<std::pair<std::string, std::vector<std::uint64_t>>>;

/// The game invariants in `violations`, and the devices each names.
Broken broken(std::span<const Violation> violations) {
    Broken out;

    for (const auto& violation : violations)
        out.emplace_back(violation.name, violation.devices);

    return out;
}

/**
 * Game invariants (docs/full-root.md), full-invariants: a per-device one, a total,
 * an escrow token held by exactly one player, gems conserved and a function of the whole game, checked by the root at
 * most once a second and warned of once two checks in a row find them; raised and cleared, never refusing; checked
 * again after a restart; and over a correction's result before it is issued.
 */
void invariants(const std::vector<std::uint8_t>& package) {
    enum : std::size_t { Ecto = 0, Score = 5, Token = 7 };
    Field field(package);
    field.open();
    const auto shown = [&] { return broken(field.run(Root).violations()); };

    field.pass(2000ms);
    require(shown() == Broken{{"one token", {}}}, "at the start nobody holds the token");
    require(field.node(Root).warning() == "invariant \"one token\" does not hold", "the organizer sees it");

    require(field.input(Ann, "take"), "Ann takes the token");
    require(field.settle([&] { return field.agreed(Ann) && shown().empty(); }), "cleared once the root has her record");
    require(field.input(Ben, "take"), "Ben takes another, which the root warns of but does not refuse");
    require(field.settle([&] { return field.agreed(Ben) && shown() == Broken{{"one token", {}}}; }), "raised again");
    require(field.value(Ben, Token) == 1, "Ben holds it all the same");
    require(field.input(Ben, "drop"), "Ben drops it");
    require(field.settle([&] { return field.agreed(Ben) && shown().empty(); }), "cleared");

    for (int i = 0; i < 4; ++i)
        require(field.input(Ann, "bust"), "Ann busts");

    require(field.input(Ben, "bust"), "Ben busts");
    require(field.settle([&] {
        return field.agreed(Ann) && field.agreed(Ben) &&
               shown() == Broken{{"ectoplasm at most 3", {mac(Ann)}}, {"score in play", {}}};
    }),
            "Ann's ectoplasm breaks the per-device invariant, the five scores the total");

    field.restart(Root);
    field.pass(3000ms);
    require(shown() == Broken{{"ectoplasm at most 3", {mac(Ann)}}, {"score in play", {}}},
            "a restarted root finds the same over the views its archive replayed");

    // A correction that clears her ectoplasm would leave her score above it: warned of first, issued all the same.
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.pause(local); });
    field.pass(2000ms);
    std::vector<Violation> previewed;
    field.act(Root, [&](tet::test::Node& n, std::uint64_t local) {
        previewed = n.preview(mac(Ann), std::vector{write(field, Ecto, 0)}, local);
    });
    require(broken(previewed) == Broken{{"score in play", {}}, {"score follows ectoplasm", {}}},
            "the preview warns that her score would be above her ectoplasm");
    const auto number = correct(field, Ann, {write(field, Ecto, 0)});
    require(field.settle([&] {
        return status(field, number) == Status::Delivered && field.agreed(Ann) &&
               shown() == Broken{{"score in play", {}}, {"score follows ectoplasm", {}}};
    }),
            "delivered, and the root finds what the preview said");
    std::cout << "game invariants: raised and cleared, never refusing; checked after a restart and before a correction\n";
}

/**
 * The check at scale (docs/full-root.md): 200 players of 8 fields, with `conserved`
 * reading their initial states, in the MCU's arena of words (`Invariants::arena_bytes`). Prints the time of a check and
 * the smallest arena that holds it.
 */
void invariants_at_scale(const std::vector<std::uint8_t>& package) {
    using Invariants = tet::partial::Invariants;
    const auto index = tet::decode_package_index(package);
    const tet::PackageCode code = [&](tet::PackageIndex::Range range) {
        return std::string(reinterpret_cast<const char*>(package.data()) + range.offset, range.size);
    };
    const auto player = *index.find_class("player");
    const auto game =
        bayou::load_class<bayou::SessionGame>(index, code, player, std::nullopt, bayou::SessionGame::arena_bytes);
    require(game->field_count() == 8, "a player has 8 fields");
    const auto state = game->initial();
    std::vector<Invariants::Device> devices;

    for (std::uint64_t i = 0; i < 200; ++i)
        devices.push_back({.class_index = player, .id = 0x24'0a'c4'00'00'00 + i, .game = game.get(), .state = &state});

    const auto start = [&](const Invariants::Device&) { return state; };
    const auto fits = [&](std::size_t words) {
        try {
            Invariants invariants(code(index.invariants), start, words * sizeof(JSWord));
            return broken(invariants.check(devices)) == Broken{{"one token", {}}};
        } catch (const std::runtime_error&) {
            return false;
        }
    };
    std::size_t low = 1024;
    std::size_t high = Invariants::arena_bytes / sizeof(JSWord);
    require(fits(high), "200 players of 8 fields are checked in the MCU's arena");

    while (high - low > 16) {
        const auto middle = (low + high) / 2;
        (fits(middle) ? high : low) = middle;
    }

    Invariants invariants(code(index.invariants), start);
    const auto began = std::chrono::steady_clock::now();

    for (int i = 0; i < 10; ++i)
        invariants.check(devices);

    const auto took = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began) / 10;
    std::cout << "game invariants at scale: 200 players of 8 fields checked in " << took.count() << " ms (host); the "
              << "check needs " << high << " of the arena's " << Invariants::arena_bytes / sizeof(JSWord) << " words\n";
}

/**
 * Ann plays out of the root's reach and Ben walks between her and the root, never within reach of both: her records
 * reach the root and its ack reaches her through him, whether he plays himself or only relays.
 */
void relaying(const std::vector<std::uint8_t>& package, bool ben_plays) {
    Field field(package, ben_plays ? "player" : "");
    field.open();
    require(field.settle([&] { return lights(field, Ann).has_value() && (!ben_plays || lights(field, Ben)); }),
            "the players heard the lights");

    // The walk between the two ends passes a place out of reach of everyone. Ben stays at an end until `done`: in a
    // game with shared values records give way to them, waiting up to a minute to fill a frame.
    const auto walk = [&](double x, const std::function<bool()>& done) {
        field.place(Ben, 500.0);
        field.pass(6000ms);
        field.place(Ben, x);
        return field.settle(done, 400'000ms);
    };

    field.away(Ann);
    field.pass(6000ms);

    for (int i = 0; i < 3; ++i)
        require(field.input(Ann, "bust"), "Ann busts out of reach");

    const auto& records = field.run(Ann).records();
    const auto made = records.made();
    require(walk(1003.0, [&] { return field.node(Ben).relay().stored() > 0; }), "Ben holds Ann's records");

    if (ben_plays)
        require(field.input(Ben, "bust"), "Ben busts with the lights he heard");

    require(field.views(Ann).admitted < made, "the root does not hold them yet");
    require(walk(1.5, [&] { return field.views(Ann).admitted == made; }) && field.root(Ann, Score) == 3,
            "the root holds Ann's records");
    require(records.acked() < made, "Ann does not know yet");

    if (ben_plays)
        require(field.settle([&] { return field.agreed(Ben); }, 400'000ms), "the root holds Ben's own record");

    require(walk(1003.0, [&] { return field.agreed(Ann); }), "the root's ack reached Ann");

    const auto& relay = field.node(Ben).relay();
    std::cout << "carried by " << (ben_plays ? "a player" : "a device outside the game") << ": " << relay._sent_up
              << " up, " << relay._sent_down << " down\n";
}

/**
 * Ben and Cat both carry Ann's records. The root does not hear Ben, who hears it and sends them on in vain, next to
 * Cat; Cat keeps hers, and they reach the root when she does.
 */
void carried_in_vain(const std::vector<std::uint8_t>& package) {
    Field field(package, "player", 4);
    field.place(Cat, 3.0);
    field.open();
    require(field.settle([&] { return lights(field, Ann).has_value(); }), "Ann heard the lights");
    field.away(Ann);
    field.place(Ben, 1002.0);
    field.place(Cat, 1003.0);
    field.pass(7000ms);

    for (int i = 0; i < 3; ++i)
        require(field.input(Ann, "bust"), "Ann busts out of reach");

    const auto& ben = field.node(Ben).relay();
    const auto& cat = field.node(Cat).relay();
    // Records give way to shared values, waiting up to a minute to fill a frame.
    require(field.settle([&] { return ben.stored() > 0 && cat.stored() > 0; }, 400'000ms), "both hold Ann's records");
    field.resident(Root).deaf_to = Ben;

    field.place(Ben, 5.0);
    field.place(Cat, 10.0);
    field.pass(12'000ms);
    require(ben._sent_up >= 2 && field.views(Ann).admitted == 0, "Ben sends them on in vain");

    field.place(Ben, 500.0);
    field.place(Cat, 1.5);
    field.pass(15'000ms);
    require(field.views(Ann).admitted == 3, "Cat still holds them and the root hears her");
    std::cout << "carried in vain by one, then by another: " << ben._sent_up << " and " << cat._sent_up << " up\n";
}

/// After a minute of sends the root does not hear, a visit of 10 s to it is enough.
void brief_visit(const std::vector<std::uint8_t>& package) {
    Field field(package);
    field.open();
    require(field.settle([&] { return lights(field, Ann).has_value(); }), "Ann heard the lights");
    field.away(Ann);
    field.place(Ben, 1002.0);
    field.pass(7000ms);

    for (int i = 0; i < 3; ++i)
        require(field.input(Ann, "bust"), "Ann busts out of reach");

    // Records give way to shared values, waiting up to a minute to fill a frame.
    require(field.settle([&] { return field.node(Ben).relay().stored() > 0; }, 400'000ms), "Ben holds Ann's records");
    field.resident(Root).deaf_to = Ben;
    field.place(Ben, 5.0);
    field.pass(58'000ms);
    require(field.node(Ben).relay()._sent_up > 1 && field.views(Ann).admitted == 0, "Ben sends in vain");

    field.resident(Root).deaf_to.reset();
    field.pass(10'000ms);
    require(field.views(Ann).admitted == 3, "the root holds Ann's records");
}

/**
 * The root takes a record that repeats as a sign that its Flood does not reach the device, only if the device itself
 * sent it: a copy another device carried says nothing of that.
 */
void carried_copies_keep_the_flood_ttl(const std::vector<std::uint8_t>& package) {
    Field field(package);
    field.open();
    require(field.settle([&] { return lights(field, Ann).has_value(); }), "Ann heard the lights");
    require(field.input(Ann, "bust") && field.settle([&] { return field.agreed(Ann); }), "the root holds a bust");

    std::vector<std::uint8_t> again(32);
    bayou::detail::PacketWriter writer(again);
    require(writer.byte(tet::UplinkFrame::tag) &&
                writer.number(static_cast<std::uint32_t>(field.node(Root).device().state().session)) &&
                writer.value(mac(Ann), tet::device_id_bytes) &&
                writer.number(field.node(Root).device().state().admission(mac(Ann))->owner) && writer.number(1) &&
                writer.byte(1) &&
                writer.number(1) && writer.byte('x'),
            "a frame of her first record fits");
    again.resize(writer.size());

    const auto hear = [&](std::size_t sender) {
        for (unsigned i = 0; i < tet::FloodTtlConfig{}.misses; ++i)
            field.act(Root, [&](tet::test::Node& n, std::uint64_t local) { n.receive(mac(sender), again, local); });

        return field.node(Root).airtime().flood().ttl();
    };
    const auto before = field.node(Root).airtime().flood().ttl();
    const auto duplicates = field.run(Root).root()->_duplicates;
    require(hear(Ben) == before, "copies Ben carries do not raise the TTL");
    require(field.run(Root).root()->_duplicates == duplicates + tet::FloodTtlConfig{}.misses, "they are repeats");
    require(hear(Ann) > before, "Ann's own repeats do");
}

/// The root's acks drop a frame a device carries for another that reached the root by itself.
void nothing_carried_in_reach(const std::vector<std::uint8_t>& package) {
    Field field(package);
    field.open();
    require(field.settle([&] { return lights(field, Ann).has_value(); }), "Ann heard the lights");

    // Ann is between the root and Ben, who is two hops from the root: Flood connects them.
    field.place(Ann, 5.0);
    field.place(Ben, 10.0);
    field.pass(6000ms);
    const auto& relay = field.node(Ben).relay();
    const auto before = relay._sent_up;

    for (int i = 0; i < 5; ++i) {
        require(field.input(Ann, "bust"), "a bust");
        field.pass(8000ms);
    }

    require(field.settle([&] { return field.agreed(Ann); }, 400'000ms), "the root holds every bust");
    require(relay._sent_up == before && relay.stored() == 0, "Ben sends none of them again");
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: full_final_schwi_tests <bayou-js-dir>");
    final_effects(read_package(argv[1], "lights-score"));
    unheard_pause(read_package(argv[1], "lights-score"));
    late_pause_undone(read_package(argv[1], "lights-score"));
    late_pause_if_alone(read_package(argv[1], "lights-score"));
    late_pause_keeps_interactions(read_package(argv[1], "lights-score"));
    late_storm(read_package(argv[1], "late-storm"));
    late_storm_and_pause(read_package(argv[1], "late-storm"));
    lasting_storms(read_package(argv[1], "lasting-storm"));
    requests(read_package(argv[1], "lights-score"));
    corrections(read_package(argv[1], "lights-score"));
    live_corrections(read_package(argv[1], "lights-score-live"));
    provisioning(read_package(argv[1], "lights-score"));
    live_corrections_in_provisioning(read_package(argv[1], "lights-score-live"));
    expected_hours(read_package(argv[1], "lights-score"));
    invariants(read_package(argv[1], "full-invariants"));
    relaying(read_package(argv[1], "lights-score"), true);
    relaying(read_package(argv[1], "lights-score"), false);
    carried_in_vain(read_package(argv[1], "lights-score"));
    brief_visit(read_package(argv[1], "lights-score"));
    carried_copies_keep_the_flood_ttl(read_package(argv[1], "lights-score"));
    carried_copies_keep_the_flood_ttl(read_package(argv[1], "lights-score-live"));
    nothing_carried_in_reach(read_package(argv[1], "lights-score"));
    invariants_at_scale(read_package(argv[1], "full-invariants"));
    std::cout << "Final local effects under a full root passed\n";
}
