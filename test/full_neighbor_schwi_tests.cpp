// Neighborhood interactions under a full root (tet/docs/neighborhood-interactions.md#both-kinds-of-root), through Node
// over the Schwi radio: the full-charging example, the charging and GhostBuster walks played by owner histories. Packs
// walk up to chargers and away, so chargers enter and leave by signal strength; a button binds the nearest open charger
// heard lately and another surveys the best level in reach; ticks drain, recharge and fire by the trigger the poll
// function reads; a storm's reaction reads the battery. Every event a pack makes is an operation of its own history
// with its reads recorded, and the root commits it as the pack played it: the neighbor values travel on the
// advertisement, no publication carries them, and replay on the root never asks the neighbor table.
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


enum : std::size_t { Root, ChargerA, ChargerB, Pat, Quin, Count };

/// The class each device declares.
std::array<const char*, Count> classes{"base", "charger", "charger", "pack", "pack"};

std::vector<std::uint8_t> package;
std::filesystem::path archive_root;
std::filesystem::path archive; ///< The root's archive of the field being made, a directory per field.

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
    esp_partition_t journal{16 * 4096}, first{32 * 4096}, second{32 * 4096};
    std::mt19937_64 random;
    SchwiTransport transport;
    std::unique_ptr<Router> router;
    std::unique_ptr<tet::test::Node> node;

    explicit Resident(std::size_t i)
        : index(i), skew(1000 + 333'333 * i), random(i),
          transport(SchwiAddress{.value = static_cast<std::uint8_t>(i + 1)}) {
        router = std::make_unique<Router>(transport, Router::Config{.ttl = tet::fixed_flood_ttl});
        tet::test::Node::RootServices services;

        // The root plays the base and replays the chargers' and packs' histories: three engines.
        if (index == Root)
            services =
                bayou::file_root_services(archive, {.class_arena_bytes = bayou::SessionGame::arena_bytes,
                                                         .total_arena_bytes = 3 * bayou::SessionGame::arena_bytes});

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

/// A field where the strength falls 4 dB a metre from −30 dBm and reach ends at 6 m: the example's thresholds make up
/// to 1 m touch and up to 3 m near, with half a metre of hysteresis. The root stands within reach of everyone.
struct Field {
    schwi::Simulation sim{{.radio = {.rssi_from_distance = [](double distance) { return -30.0 - 4 * distance; },
                                     .reachability_threshold = -54.0,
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

        // The base in the middle, 5 m from each charger and pack: no pack hears a charger near yet.
        const std::array<schwi::Position, Count> at{{{0, 0}, {0, 5}, {0, -5}, {5, 0}, {-5, 0}}};

        for (std::size_t i = 0; i < Count; ++i) {
            nodes.push_back(sim.add_device(type));
            sim.set_position(nodes[i], at[i]);
        }

        const auto index = tet::decode_package_index(package);
        const tet::Setup plan{.name = "full-charging",
                              .revision = 1,
                              .game = index.name,
                              .entries = {}};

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

    /// Owner `i`'s number: its position among the members the root lists, plus two.
    std::uint32_t owner(std::size_t i) {
        return tet::test::owner_of(node(Root).device().state(), mac(i));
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

    /// A pack's hardware reading changes, and the hardware says so.
    void set(std::size_t i, const std::string& reading, std::int32_t value) {
        node(i).hardware().set(reading, value);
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

    /// A pack's state value, by its name in the render: a word, or a device id field's 6-byte id.
    std::uint64_t pack(std::size_t i, const std::string& word) {
        const auto text = shown(i);
        const auto at = text.find(word + "=");
        require(at != std::string::npos, "the pack renders the word");
        return std::stoull(text.substr(at + word.size() + 1));
    }

    const bayou::SessionReplica& history(std::size_t holder, std::size_t i) {
        const auto* replica = node(holder).owner(owner(i));
        require(replica != nullptr, "the history is held");
        return *replica;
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

    /// The root committed every operation of a pack's history, and the pack holds the committed state.
    bool agreed(std::size_t i) {
        const auto& root = history(Root, i);
        const auto& progress = root.progress();
        return progress.committed == progress.received[0] + progress.received[1] &&
               root.view() == root.committed_view() && history(i, i).view() == root.committed_view();
    }
};

void walk() {
    archive = archive_root / "walk";
    Field field;
    field.act(Root, [&](tet::test::Node& n, std::uint64_t local) { n.create_session(field.setup, local); });
    field.pass(3000ms);

    for (std::size_t i = 0; i < Count; ++i)
        require(field.node(i).status() == tet::test::Node::Status::Loaded && field.node(i).full(),
                "every device plays");

    for (const auto i : {Pat, Quin})
        field.set(i, "button", 0);

    field.set(Pat, "battery", 80);
    field.set(Quin, "battery", 10);
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
    field.pass(5000ms);
    require(field.pack(Pat, "docked") == 0 && field.pack(Quin, "docked") == 0, "far chargers dock nobody");
    require(!field.input(Pat, "arrive"), "no button makes an arrival");
    require(field.pack(Pat, "charge") < 60, "the pack drains a charge a second");

    // Pat walks up to charger A: it enters, near and open, and recharges ten a second while there.
    field.move(Pat, {1, 5});
    field.pass(3000ms);
    require(field.pack(Pat, "docked") == 1 && field.pack(Pat, "station") == mac(ChargerA),
            "Pat docks at A, its station the charger's MAC");
    const auto docked = field.pack(Pat, "charge");
    field.pass(3000ms);
    require(field.pack(Pat, "charge") > docked + 20, "and recharges there");
    const auto before = field.pack(Pat, "charge");
    require(field.input(Pat, "draw") && field.pack(Pat, "charge") >= before + 10 - 1, "and draws from it");

    // A names itself its warden, a device id it advertises in its six bytes; Pat copies it from the charger it binds.
    // Under a full root `self.id` is the owner id, so the warden is A's owner id, not its MAC.
    require(field.input(ChargerA, "guard"), "A guards");
    field.pass(2000ms);
    const auto warden = field.pack(ChargerA, "warden");
    require(warden == field.owner(ChargerA) && field.input(Pat, "watch") && field.pack(Pat, "ward") == warden,
            "Pat's device id field holds A's warden, as A advertised it");

    // The trigger, polled: the beam fires each second, advertised, and is off once released.
    field.set(Pat, "button", 1);
    field.pass(3000ms);
    require(field.pack(Pat, "beam") == 1 && field.pack(Pat, "shots") >= 2, "holding the trigger fires the beam");
    field.set(Pat, "button", 0);
    field.pass(2000ms);
    require(field.pack(Pat, "beam") == 0, "released, the beam is off");
    require(field.input(Pat, "check") && field.pack(Pat, "cell") == 80, "check reads the battery");

    // Pat walks off: still in reach, but far, so it leaves the dock; the nearest open charger heard lately is still A.
    field.move(Pat, {4.5, 5});
    field.pass(8000ms);
    require(field.pack(Pat, "undocked") == 1, "Pat undocks when A is far");

    // A closes: Quin walking up does not dock until it opens.
    require(field.input(ChargerA, "close"), "A closes");
    field.move(Quin, {-1, 5});
    field.pass(3000ms);
    require(field.pack(Quin, "docked") == 0, "a closed charger docks nobody");
    require(field.input(ChargerA, "open"), "A opens");
    field.pass(3000ms);
    require(field.pack(Quin, "docked") == 1, "Quin docks once it is open");

    // Paused: Pat walks to charger B and docks only when the run resumes; no tick fires meanwhile.
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.pause(local); });
    field.pass(1000ms);
    const auto paused = field.pack(Pat, "charge");
    field.move(Pat, {1, -5});
    field.pass(5000ms);
    require(field.pack(Pat, "docked") == 1 && field.pack(Pat, "charge") == paused, "nothing happens while paused");
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
    field.pass(3000ms);
    require(field.pack(Pat, "docked") == 2 && field.pack(Pat, "station") == mac(ChargerB), "B enters at resume");

    // Pat walks out of everyone's reach but the root's: B is not heard for the leave time.
    field.move(Pat, {5, 0});
    field.pass(6000ms);
    require(field.pack(Pat, "undocked") == 2, "a charger not heard for 4 s left");
    require(!field.input(Pat, "draw"), "nobody to draw from");

    // Quin surveys the best level among the chargers it hears, every one heard in the last 10 s.
    require(field.input(ChargerB, "boost"), "B boosts its level");
    field.move(Quin, {0, 1});
    field.pass(3000ms);
    require(field.input(Quin, "survey") && field.pack(Quin, "best") == 20, "the best level in reach");

    // The organizer's storm: each pack's reaction reads its own battery.
    require(field.input(Root, "warn"), "the organizer warns of a storm");
    require(field.settle([&] { return field.pack(Pat, "shielded") == 1; }, 30'000ms), "Pat's battery holds");
    field.pass(3000ms);
    require(field.pack(Quin, "shielded") == 0, "Quin's does not");

    // The root commits every pack's events as the pack played them: what it read is in each operation.
    for (const auto i : {Pat, Quin})
        require(field.settle([&] { return field.agreed(i); }), "the root commits the pack's history as played");

    const auto* run = field.node(Quin).full();
    require(run && run->neighbors() && run->publications()._sent == 0, "no publication carries a neighborhood value");

    for (std::size_t i = 0; i < Count; ++i)
        require(field.node(i).error() == std::nullopt, "nobody failed");

    std::cout << "full-root neighborhood: Pat charge " << field.pack(Pat, "charge") << ", shots "
              << field.pack(Pat, "shots") << ", " << field.history(Root, Pat).progress().committed
              << " operations committed\n";
}

/// Pat's play, its ticks merging or not: its rendered state at the end, its history's operations, the flash its
/// journal wrote and the most operations its history held at once.
struct Played {
    std::string state;
    std::uint32_t operations = 0;
    std::size_t bytes = 0;
    std::size_t most = 0;
};

/// Opens the run with Pat's ticks merging or not and starts it.
void open(Field& field, bool merging) {
    field.act(Root, [&](tet::test::Node& n, std::uint64_t local) { n.create_session(field.setup, local); });
    field.pass(3000ms);

    for (const auto i : {Pat, Quin}) {
        field.set(i, "button", 0);
        field.set(i, "battery", 80);
    }

    // A test knob: whether the pack's ticks merge (tet/docs/neighborhood-interactions.md#tick-merging).
    const_cast<tet::FullRun*>(field.node(Pat).full())->merging = merging;
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
}

/// How Pat plays: alone, then docked at charger A, a pause, then rounds of 30 s alone with the trigger held 3 s.
struct Script {
    std::string name;
    std::chrono::milliseconds alone{}, docked{}, paused{};
    int rounds = 0;

    std::uint64_t seconds() const {
        return static_cast<std::uint64_t>((alone + docked + paused).count() / 1000 + 30 * rounds);
    }
};

/**
 * Pat's play in the root's reach by `script`. Its state is taken at the end, then the root commits everything it made
 * and agrees with it: merged runs replay on the root as their firings did on the pack.
 */
Played play(bool merging, const Script& script) {
    archive = archive_root / ((merging ? "merged-" : "plain-") + script.name);
    Field field;
    open(field, merging);
    const auto written = field.resident(Pat).journal.bytes_written;
    Played out;

    // A second at a time, noting the most operations Pat's history held at once.
    const auto pass = [&](std::chrono::milliseconds duration) {
        for (auto passed = 0ms; passed < duration; passed += 1000ms) {
            field.pass(1000ms);
            out.most = std::max(out.most, field.history(Pat, Pat).retained_operations());
        }
    };

    pass(script.alone);
    field.move(Pat, {1, 5});
    pass(script.docked);
    field.move(Pat, {5, 0});
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.pause(local); });
    pass(script.paused);
    require(field.node(Pat).full()->merged() == 0, "a pause closes the open run");
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });

    for (int round = 0; round < script.rounds; ++round) {
        field.set(Pat, "button", 1);
        pass(3000ms);
        field.set(Pat, "button", 0);
        pass(27'000ms);
    }

    out.state = field.shown(Pat);
    out.bytes = field.resident(Pat).journal.bytes_written - written;
    require(field.node(Pat).error() == std::nullopt, "Pat plays on");
    require(field.settle([&] { return field.agreed(Pat); }), "the root commits Pat's history as played");
    out.operations = field.history(Root, Pat).progress().received[1];
    return out;
}

/**
 * How long Pat plays out of the root's reach before its history's window is full and refuses its events, in seconds,
 * and how many operations it then holds: Pat and charger A walk away together, then Pat spends 30 s at the charger and
 * 90 s away from it, holding the trigger 3 s every 30 s, until a whole minute adds no operation.
 */
std::pair<std::uint64_t, std::uint32_t> fill(bool merging) {
    archive = archive_root / (merging ? "fill-merged" : "fill");
    Field field;
    open(field, merging);
    field.pass(2000ms);
    field.move(ChargerA, {0, 30});
    field.move(Pat, {0, 35});
    const auto start = field.now;
    const auto& own = field.history(Pat, Pat);
    std::uint32_t held = 0;
    auto grew = field.now;

    for (int cycle = 0; field.now - grew < 60'000ms; ++cycle) {
        require(field.now - start < 4h, "the window fills within four hours");
        field.move(Pat, {0, cycle % 4 == 0 ? 31.0 : 35.0});

        for (int second = 0; second < 30; ++second) {
            field.set(Pat, "button", second < 3 ? 1 : 0);
            field.pass(1000ms);

            if (own.progress().received[1] > held) {
                held = own.progress().received[1];
                grew = field.now;
            }
        }
    }

    require(field.history(Root, Pat).progress().received[1] < held, "the root heard nothing of it");
    return {static_cast<std::uint64_t>((grew - start).count() / 1000), held};
}

/**
 * Tick merging under a full root (tet/docs/neighborhood-interactions.md#tick-merging): the same play merged and not ends
 * in the same state, which the root replays from either history; merging writes far fewer operations and far less
 * flash, and keeps a pack out of the root's reach playing far longer before its window is full.
 */
/**
 * The partial-root merging property test (partial_tick_tests) under a full root: two fields play the same random steps,
 * Pat's ticks merging in one and not in the other; Pat's state is equal after every step, and at the end each root has
 * committed and replayed Pat's history to the same state. A step is a second of play after one of: nothing, the trigger
 * pressed or released, Pat walking up to charger A or away, `check`, `draw`, or a 2 s pause. Thirty steps keep the
 * unmerged history within its window. Returns the operations of each history.
 */
std::pair<std::uint32_t, std::uint32_t> random_play(std::uint64_t seed) {
    std::array<std::unique_ptr<Field>, 2> fields;
    std::mt19937_64 random(seed);

    for (std::size_t f = 0; f < 2; ++f) {
        archive = archive_root / ("random-" + std::to_string(seed) + "-" + std::to_string(f));
        fields[f] = std::make_unique<Field>();
        open(*fields[f], f == 0);
        fields[f]->pass(2000ms);
    }

    for (int step = 0; step < 30; ++step) {
        const auto action = random() % 8;
        const auto trigger = random() % 2;

        for (auto& field : fields) {
            switch (action) {
            case 1:
                field->set(Pat, "button", static_cast<std::int32_t>(trigger));
                break;
            case 2:
                field->move(Pat, {1, 5});
                break;
            case 3:
                field->move(Pat, {5, 0});
                break;
            case 4:
                field->input(Pat, "check");
                break;
            case 5:
                field->input(Pat, "draw");
                break;
            case 6:
                field->act(Root, [](tet::test::Node& n, std::uint64_t local) { n.pause(local); });
                field->pass(2000ms);
                field->act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
                break;
            default:
                break;
            }

            field->pass(1000ms);
        }

        require(fields[0]->shown(Pat) == fields[1]->shown(Pat), "merged and unmerged play are equal at every step");
        require(fields[1]->history(Pat, Pat).retained_operations() < 90, "the unmerged window did not fill");
    }

    // Paused, nothing more fires, and each root commits what Pat made.
    for (auto& field : fields) {
        field->act(Root, [](tet::test::Node& n, std::uint64_t local) { n.pause(local); });
        field->pass(5000ms);
        require(field->settle([&] { return field->agreed(Pat); }), "the root replays Pat's history to its state");
        require(field->node(Pat).full()->merged() == 0, "nothing is left in RAM");
    }

    require(fields[0]->history(Root, Pat).committed_view() == fields[1]->history(Root, Pat).committed_view(),
            "both roots replay Pat to the same state");
    return {fields[0]->history(Root, Pat).progress().received[1], fields[1]->history(Root, Pat).progress().received[1]};
}

void merged_runs() {
    std::uint32_t merged_ops = 0, plain_ops = 0;
    constexpr std::uint64_t seeds = 20;

    for (std::uint64_t seed = 1; seed <= seeds; ++seed) {
        const auto [merged, plain] = random_play(seed);
        merged_ops += merged;
        plain_ops += plain;
    }

    std::cout << "full-root merging property: " << seeds << " seeds of 30 random steps equal at every step and in "
              << "the root's replay; " << merged_ops << " operations merged against " << plain_ops << "\n";
}

void measured_runs() {
    // Unmerged, the root's commits reach the pack more slowly than one a second, so a short play keeps the unmerged
    // pack's window from filling and the two compare.
    const Script short_play{.name = "short", .alone = 20'000ms, .docked = 10'000ms, .paused = 5000ms, .rounds = 1};
    const auto merged = play(true, short_play);
    const auto plain = play(false, short_play);
    std::cout << "full-root merging, " << short_play.seconds() << " s with a pause: merged " << merged.operations
              << " operations (" << merged.most << " held at most), unmerged " << plain.operations << " ("
              << plain.most << ")\n  " << merged.state << "\n";
    require(plain.most < 80, "the unmerged pack's window did not fill");
    require(merged.state == plain.state, "merged and unmerged play end in the same state");
    require(merged.operations * 3 < plain.operations, "merging makes far fewer operations");

    // As ghostbuster_schwi_tests measures a pack under a partial root: a minute alone, a minute at the charger, a pause,
    // three minutes with the trigger held 3 s every 30 s.
    const Script ghost{.name = "ghost", .alone = 60'000ms, .docked = 60'000ms, .paused = 10'000ms, .rounds = 6};
    const auto long_merged = play(true, ghost);
    const auto long_plain = play(false, ghost);

    for (const auto& [name, use] : {std::pair{"merged", long_merged}, std::pair{"unmerged", long_plain}})
        std::cout << "  " << name << ", " << ghost.seconds() << " s: " << use.operations << " operations, "
                  << use.most << " held at most, " << use.bytes << " B of flash, " << use.bytes * 3600 / ghost.seconds()
                  << " B/h\n";

    require(long_merged.most * 4 < long_plain.most && long_merged.bytes * 4 < long_plain.bytes,
            "merged runs keep the window nearly empty and write far less flash");

    const auto [merged_s, merged_ops] = fill(true);
    const auto [plain_s, plain_ops] = fill(false);
    std::cout << "full-root window out of the root's reach: merged full after " << merged_s << " s (" << merged_ops
              << " operations), unmerged after " << plain_s << " s (" << plain_ops << " operations)\n";
    require(merged_s > 4 * plain_s, "merging keeps a pack playing far longer without the root");
}

/**
 * Ticks under remoteReconciliation "always" (full-ticks; tet/docs/neighborhood-interactions.md#remote-reconciliation):
 * each firing is its own operation, replayed by the root in commit order. Pat fires out of the root's reach while the
 * root empties its charge in Pat's history: the firings after the empty are refused at commit and do nothing, and Pat
 * adopts the committed state.
 */
void always_ticks(const std::vector<std::uint8_t>& ticks) {
    const auto charging = std::exchange(package, ticks);
    const auto kinds = std::exchange(classes, {"base", "pack", "pack", "pack", "pack"});
    archive = archive_root / "always";
    Field field;
    open(field, true);
    field.set(Pat, "button", 1);
    field.pass(5000ms);
    require(field.node(Pat).full()->merged() == 0 && field.history(Pat, Pat).progress().received[1] >= 8,
            "each firing is its own operation");

    field.move(Pat, {0, 35});
    field.pass(2000ms);
    auto emptied = bayou::Result::Invalid;
    field.act(Root, [&](tet::test::Node& n, std::uint64_t local) {
        emptied = n.submit(field.owner(Pat), bayou::SessionGame::Payload{2}, local);
    });
    require(emptied == bayou::Result::Applied, "the root empties Pat's charge in its history");
    field.pass(5000ms);
    const auto shots = field.pack(Pat, "shots");

    field.move(Pat, {5, 0});
    require(field.settle([&] { return field.agreed(Pat); }), "the root commits Pat's history and Pat adopts it");
    require(field.pack(Pat, "charge") == 0, "the empty holds");
    require(field.pack(Pat, "shots") < shots, "a firing refused at commit does nothing");
    std::cout << "ticks under always: " << shots << " shots on the pack, " << field.pack(Pat, "shots")
              << " committed\n";
    package = charging;
    classes = kinds;
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: full_neighbor_schwi_tests <bayou-js-dir>");
    char pattern[] = "/tmp/tet-full-neighbor-XXXXXX";
    const char* directory = mkdtemp(pattern);
    require(directory != nullptr, "a temporary archive directory");
    archive_root = directory;
    package = read_package(argv[1], "full-charging");
    always_ticks(read_package(argv[1], "full-ticks"));
    walk();
    merged_runs();
    measured_runs();
    std::filesystem::remove_all(archive_root);
    std::cout << "Neighborhood interactions under a full root passed\n";
}
