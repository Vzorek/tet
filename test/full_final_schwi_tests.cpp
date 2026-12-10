// Every field has one writer, its own device (tet/docs/commitment-engine.md), through Node over the Schwi radio: the
// lights-score example, its house (the singleton, with the global `lights`) played on the root and two player devices,
// in the default mode: each device plays its class in `LocalPlay` and sends every record to the root, which keeps its
// view of each (`RootViews`). A bust reads the lights as the player last heard them published (`observe.global`, with
// the owner's game time at publishing), and that read is a fact: a player out of reach busts after the house switched
// the lights off, and the root keeps the bust whole, as the player does. Also: a bust made in a pause the player did
// not hear is kept, the root rebuilds its views after a restart, and a device's records made before a power cut go out
// after it. While running the root writes no device's state under remoteReconciliation "never"; while paused the
// organizer may correct one (lights-score-paused): delivered while paused, not applied by a device that did not hear
// the pause, sent until delivered, kept across a root restart, undelivered at resume; an environment value lowered at a
// new generation, which an older copy does not raise again; a value's 128th correction refused. The root checks the
// game's invariants (full-invariants): raised and cleared as play goes on, again after a restart, and warned of before
// a correction is issued. A device out of the root's reach sends its records and hears their acks through another that
// walks between them, playing or only relaying (tet/docs/relays.md).
#include "support/recording_hardware.hpp"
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
    esp_partition_t journal{64 * 4096}, first{32 * 4096}, second{32 * 4096};
    std::mt19937_64 random;
    SchwiTransport transport;
    std::unique_ptr<Router> router;
    std::unique_ptr<tet::test::Node> node;
    std::optional<std::size_t> deaf_to; ///< The resident whose frames it does not hear.

    Resident(std::size_t i, std::string plays)
        : index(i), class_name(std::move(plays)), skew(1000 + 333'333 * i), random(i),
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
            mac(index), "generic", class_name, Router::max_payload_size, index == Root,
            [this] { return random(); }, tet::RootType::Full);
        node->send = [this](const std::vector<std::uint8_t>& bytes, std::uint8_t ttl) {
            router->send(packet(bytes), ttl);
        };
        node->send_nearby = [this](const std::vector<std::uint8_t>& bytes) { router->send(packet(bytes), 0); };
        router->register_callback(
            [this](Packet received) {
                if (deaf_to != received.source.value - 1u)
                    node->receive(mac(received.source.value - 1u), received.payload, local());
            });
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

    explicit Field(const std::vector<std::uint8_t>& package, const std::string& ben = "player",
                   std::size_t count = 3) {
        const auto type = sim.add_device_class(
            [ben, index = std::size_t{0}]() mutable {
                const auto i = index++;
                return State{.resident = std::make_unique<Resident>(i, i == Root ? "house" : i == Ben ? ben : "player")};
            },
            schwi::on<Act>([](schwi::Context& ctx, State& state, const Act& act) {
                bind(ctx, *state.resident);
                act.run(state.resident->local());
            }),
            schwi::on<schwi::PacketReceived>([](schwi::Context& ctx, State& state, const schwi::PacketReceived& event) {
                bind(ctx, *state.resident);
                state.resident->transport.handle_radio_receive(event.payload);
            }));

        for (std::size_t i = 0; i < count; ++i) {
            nodes.push_back(sim.add_device(type));
            near(i);
        }

        const auto index = tet::decode_package_index(package);
        const tet::Setup plan{.name = "lights-score", .revision = 1, .game = index.name};

        for (std::size_t i = 0; i < count; ++i)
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

/// The house's lights as `i` heard them published, with the owner's game time when it published them.
std::optional<bayou::PublicationTraffic::Value> lights(Field& field, std::size_t i) {
    return field.run(i).publications().global(field.owner(Root), field.run(Root).game()->field(0).code);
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
    require(field.root(Ann, Ecto) == 1 && field.root(Ann, Score) == 1, "the bust counts for the team");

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

    // Back in reach, the root keeps Ann's bust as she made it: she read the lights on, and that read is a fact. The
    // root never judges an event; its view of Ann is her state, and it publishes her score.
    field.near(Ann);
    require(field.settle([&] { return field.agreed(Ann); }), "the root holds the bust");
    require(field.root(Ann, Ecto) == 2 && field.root(Ann, Score) == 2, "the bust counts whole");

    // The root's should view judges her bust again with the lights it committed, off: there it did not happen. It only
    // advises: the drift is shown, and nothing changes her state.
    std::vector<tet::partial::RootViews::Drift> drift;
    field.act(Root, [&](tet::test::Node& n, std::uint64_t local) { drift = n.drift(mac(Ann), local); });
    require(drift == std::vector<tet::partial::RootViews::Drift>{{.index = Ecto, .actual = 2, .should = 1},
                                                                 {.index = Score, .actual = 2, .should = 1}},
            "the should view leaves out the bust on lights the root had switched off");
    require(field.settle([&] {
        const auto heard =
            field.run(Ben).publications().global(field.owner(Ann), field.run(Ann).game()->field(Score).code);
        return heard && heard->value == 2;
    }),
            "Ben hears Ann's score published");

    // A restarted root rebuilds its views from its archive, the should view and its drift included.
    const auto actual = field.views(Ann).view->actual();
    const auto admitted = field.views(Ann).admitted;
    field.restart(Root);
    field.pass(3000ms);
    require(admitted > 0 && field.views(Ann).admitted >= admitted && field.views(Ann).view->actual() == actual,
            "the restarted root replays its archive to the same view");
    std::vector<tet::partial::RootViews::Drift> again;
    field.act(Root, [&](tet::test::Node& n, std::uint64_t local) { again = n.drift(mac(Ann), local); });
    require(again == drift, "and to the same drift");

    // Nothing of the root's writes a device's state.
    field.pass(3000ms);
    require(field.value(Ann, Score) == 2 && field.agreed(Ann), "the player's state stays its own");
    std::cout << "one writer per field: ecto " << field.root(Ann, Ecto) << ", score " << field.root(Ann, Score) << "\n";
}

/**
 * In the pausable game a bust made during a pause the player did not hear is kept: the root never skips an event. The
 * root writes no device's state, paused or not, unless the organizer corrects it (`corrections`).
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
    require(field.root(Ann, Ecto) == 2 && field.root(Ann, Score) == 2, "made in the pause, it is kept whole");
    require(field.value(Ann, Ecto) == 2, "the player's state stays its own");

    // Its record holds the session clock when she made it, in the pause: the should view leaves it out.
    std::vector<tet::partial::RootViews::Drift> drift;
    field.act(Root, [&](tet::test::Node& n, std::uint64_t local) { drift = n.drift(mac(Ann), local); });
    require(drift == std::vector<tet::partial::RootViews::Drift>{{.index = Ecto, .actual = 2, .should = 1},
                                                                 {.index = Score, .actual = 2, .should = 1}},
            "the should view leaves out the bust made in the pause");
    std::cout << "a pausable game: a bust in an unheard pause is kept, and left out of the should view; the root "
                 "writes no device's state\n";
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

/// The house's environment Flag `haunted` as `i`'s LVar table holds it: its value and generation, if it has the slot.
std::optional<std::pair<std::uint32_t, std::uint8_t>> haunted(Field& field, std::size_t i, std::uint32_t code) {
    const auto& table = field.run(i).carrier()->lvars();
    const auto slot = table.slot_of(code, 0);
    return slot ? std::optional(std::pair(table.value(*slot), table.generation(*slot))) : std::nullopt;
}

/**
 * Pause corrections (tet/docs/neighborhood-interactions.md#pause-corrections): the organizer's absolute values for one
 * device, delivered while paused and applied by the root's views as by the device.
 */
void corrections(const std::vector<std::uint8_t>& package) {
    Field field(package);
    field.open();
    require(field.settle([&] { return lights(field, Ann) && lights(field, Ann)->value == 1; }), "Ann heard the lights");
    require(field.input(Ann, "bust"), "a bust");
    require(field.settle([&] { return field.agreed(Ann); }), "the root holds it");

    std::string refused;
    require(correct(field, Ann, {write(field, Ecto, 5)}, &refused) == 0 &&
                refused == "a device is corrected only while the run is paused",
            "a running game is not corrected");

    // Ben is out of reach when the root pauses the run.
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
        .run = static_cast<std::uint32_t>(field.node(Root).device().state().run),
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

    // The house's environment Flag `haunted`, raised at the start, is lowered at generation 1: one `X` on the root, in
    // its table, which gossip spreads. Ben is out of reach until after the resume, so his correction is undelivered.
    const auto code = field.run(Root).carrier()->lvars().slot(0).code;
    require(haunted(field, Root, code) == std::pair(1u, std::uint8_t{0}), "the house starts haunted");
    field.away(Ben);
    field.pass(2000ms);
    const auto lowered = correct(field, Ann, {{.code = code, .value = 0}});
    require(status(field, lowered) == Status::Issued, "an environment value's correction is sent to no device");
    require(haunted(field, Root, code) == std::pair(0u, std::uint8_t{1}), "the root's table holds it at generation 1");
    const auto missed = correct(field, Ben, {write(field, Ecto, 4)});
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
    field.pass(1000ms);
    require(status(field, missed) == Status::Undelivered, "a resume ends Ben's pending correction undelivered");

    // Ben still holds the start value at generation 0, which raises nothing: he learns generation 1 instead.
    field.near(Ben);
    field.pass(10'000ms);

    for (const auto i : {Root, Ann, Ben}) {
        const auto value = haunted(field, i, code);
        require(value == std::pair(0u, std::uint8_t{1}),
                "every table holds it at generation 1: no older copy raises it");
    }

    field.restart(Root);
    field.pass(3000ms);
    require(haunted(field, Root, code) == std::pair(0u, std::uint8_t{1}), "nor the start value after a root restart");

    // A value is corrected at most 127 times in a run: the 128th is refused.
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.pause(local); });
    field.pass(1000ms);

    for (std::uint64_t i = 2; i <= 127; ++i)
        require(correct(field, Ann, {{.code = code, .value = i % 2}}) != 0, "corrections up to the 127th");

    require(correct(field, Ann, {{.code = code, .value = 1}}, &refused) == 0 &&
                refused == "that environment value was corrected 127 times in this run",
            "the 128th refused");
    std::cout << "pause corrections: delivered while paused, sent until delivered, undelivered at resume; "
                 "an environment value lowered at generation 1 stays low\n";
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
 * Game invariants (tet/docs/neighborhood-interactions.md#game-invariants), full-invariants: a per-device one, a total,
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
 * The check at scale (tet/docs/neighborhood-interactions.md#game-invariants): 200 players of 8 fields, with `conserved`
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
    require(field.settle([&] { return lights(field, Ann) && (!ben_plays || lights(field, Ben)); }),
            "the players heard the lights");

    // The walk between the two ends passes a place out of reach of everyone.
    const auto walk = [&](double x) {
        field.place(Ben, 500.0);
        field.pass(6000ms);
        field.place(Ben, x);
        field.pass(12'000ms);
    };

    field.away(Ann);
    field.pass(6000ms);

    for (int i = 0; i < 3; ++i)
        require(field.input(Ann, "bust"), "Ann busts out of reach");

    const auto& records = field.run(Ann).records();
    const auto made = records.made();
    walk(1003.0);
    require(field.node(Ben).relay().stored() > 0, "Ben holds Ann's records");

    if (ben_plays)
        require(field.input(Ben, "bust"), "Ben busts with the lights he heard");

    require(field.views(Ann).admitted < made, "the root does not hold them yet");
    walk(1.5);
    require(field.views(Ann).admitted == made && field.root(Ann, Score) == 3, "the root holds Ann's records");
    require(records.acked() < made, "Ann does not know yet");

    if (ben_plays)
        require(field.agreed(Ben), "the root holds Ben's own record");

    walk(1003.0);
    require(field.agreed(Ann), "the root's ack reached Ann");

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

    field.pass(12'000ms);
    field.resident(Root).deaf_to = Ben;
    const auto& ben = field.node(Ben).relay();
    const auto& cat = field.node(Cat).relay();
    require(ben.stored() > 0 && cat.stored() > 0, "both hold Ann's records");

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

    field.pass(12'000ms);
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
                writer.number(static_cast<std::uint32_t>(field.node(Root).device().state().run)) &&
                writer.value(mac(Ann), tet::device_id_bytes) && writer.number(1) && writer.byte(1) &&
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

    require(field.agreed(Ann), "the root holds every bust");
    require(relay._sent_up == before && relay.stored() == 0, "Ben sends none of them again");
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: full_final_schwi_tests <bayou-js-dir>");
    final_effects(read_package(argv[1], "lights-score"));
    pausable(read_package(argv[1], "lights-score-paused"));
    corrections(read_package(argv[1], "lights-score-paused"));
    expected_hours(read_package(argv[1], "lights-score"));
    invariants(read_package(argv[1], "full-invariants"));
    relaying(read_package(argv[1], "lights-score"), true);
    relaying(read_package(argv[1], "lights-score"), false);
    carried_in_vain(read_package(argv[1], "lights-score"));
    brief_visit(read_package(argv[1], "lights-score"));
    carried_copies_keep_the_flood_ttl(read_package(argv[1], "lights-score"));
    nothing_carried_in_reach(read_package(argv[1], "lights-score"));
    invariants_at_scale(read_package(argv[1], "full-invariants"));
    std::cout << "Final local effects under a full root passed\n";
}
