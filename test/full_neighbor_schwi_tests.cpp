// Neighborhood interactions under a full root (tet/docs/neighborhood-interactions.md#both-kinds-of-root), through Node
// over the Schwi radio: the full-charging example, the charging and partial-packs walks, in the default mode. Packs walk
// up to chargers and away, so chargers enter and leave by signal strength; a button binds the nearest open charger
// heard lately and another surveys the best level in reach; ticks drain, recharge and fire by the trigger the poll
// function reads; a storm's reaction reads the battery. Each device plays its class in `LocalPlay` and sends every
// record to the root, which replays it into its actual view of the device: the neighbor values travel on the
// advertisement and each record holds what it read, so the root never asks a neighbor table. Merged tick runs replay
// as their firings; a pack out of the root's reach plays on and syncs everything once back. Ticks under
// remoteReconciliation "always" (full-ticks) still play on Bayou histories, and its encounter events name a charger's
// whole id. The root's console views and encounter log, also across a root restart.
#include "bricks/tet/bayou/root_services.hpp"
#include "bricks/tet/console_views.hpp"
#include "support/recording_hardware.hpp"
#include "support/runtime_packages.hpp"
#include "support/schwi_common.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <functional>
#include <iostream>
#include <memory>
#include <random>
#include <sstream>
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

using Classes = std::array<const char*, Count>;

/// The class each device declares.
constexpr Classes classes{"base", "charger", "charger", "pack", "pack"};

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
    const char* kind;
    std::uint64_t skew;
    std::chrono::milliseconds booted{0};
    std::chrono::milliseconds now{0};
    // As on a device: a 576 KiB journal (tet/docs/runtime.md#journal).
    esp_partition_t journal{144 * 4096}, first{32 * 4096}, second{32 * 4096};
    std::mt19937_64 random;
    SchwiTransport transport;
    std::unique_ptr<Router> router;
    std::unique_ptr<tet::test::Node> node;

    Resident(std::size_t i, const char* declared)
        : index(i), kind(declared), skew(1000 + 333'333 * i), random(i),
          transport(SchwiAddress{.value = static_cast<std::uint8_t>(i + 1)}) {
        boot();
        transport.register_callback([this](Packet packet) { router->handle_packet(packet); });
    }

    /// Starts the node again on its storage and, for the root, its archive, as after a power cut.
    void boot() {
        node.reset();
        router = std::make_unique<Router>(transport, Router::Config{.ttl = tet::fixed_flood_ttl});
        tet::test::Node::RootServices services;

        // Under "always" the root plays the base and replays the chargers' and packs' histories: three engines.
        if (index == Root)
            services =
                bayou::file_root_services(archive, {.class_arena_bytes = bayou::SessionGame::arena_bytes,
                                                         .total_arena_bytes = 3 * bayou::SessionGame::arena_bytes});

        node = std::make_unique<tet::test::Node>(
            tet::test::Node::Storage{.journal = &journal, .first_library = &first, .second_library = &second},
            mac(index), "generic", kind, Router::max_payload_size, index == Root, [this] { return random(); },
            tet::RootType::Full, std::move(services));
        node->send = [this](const std::vector<std::uint8_t>& bytes, std::uint8_t ttl) {
            router->send(packet(bytes), ttl);
        };
        node->send_nearby = [this](const std::vector<std::uint8_t>& bytes) { router->send(packet(bytes), 0); };
        router->register_callback([this](Packet received) {
            node->receive(mac(received.source.value - 1u), received.payload, local(), received.rssi);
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

/// A field where the strength falls 4 dB a metre from −30 dBm and reach ends at 6 m: the example's thresholds make up
/// to 1 m touch and up to 3 m near, with half a metre of hysteresis. The root stands within reach of everyone.
struct Field {
    schwi::Simulation sim{{.radio = {.rssi_from_distance = [](double distance) { return -30.0 - 4 * distance; },
                                     .reachability_threshold = -54.0,
                                     .delivery_delay = 2ms}}};
    std::vector<schwi::TypedDeviceHandle<State>> nodes;
    std::chrono::milliseconds now{0};
    std::uint64_t setup = 0;

    explicit Field(const std::vector<std::uint8_t>& game = package, const Classes& kinds = classes) {
        const auto type = sim.add_device_class(
            [index = std::size_t{0}, kinds]() mutable {
                const auto i = index++;
                return State{.resident = std::make_unique<Resident>(i, kinds[i])};
            },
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

        const auto index = tet::decode_package_index(game);
        const tet::Setup plan{.name = "full-charging", .revision = 1, .game = index.name};

        for (std::size_t i = 0; i < Count; ++i)
            node(i).library().put(game);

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

    /// A power cut: `i` starts again from its journal, the root from its archive too.
    void restart(std::size_t i) {
        act(i, [this, i](tet::test::Node&, std::uint64_t) {
            resident(i).booted = resident(i).now;
            resident(i).skew = 0;
            resident(i).boot();
        });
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

    /// Under "always": owner `i`'s history on `holder`.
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

    const tet::test::Node::PartialRun& run(std::size_t i) {
        const auto* out = node(i).partial();
        require(out != nullptr, "the default mode plays as a partial run");
        return *out;
    }

    /// The root's views of device `i`.
    const tet::partial::RootViews::Device& views(std::size_t i) {
        const auto* device = run(Root).views()->device(mac(i));
        require(device != nullptr, "the root keeps views of every device");
        return *device;
    }

    /// The root holds every record device `i` made and has acknowledged it, and its actual view is the device's state.
    bool agreed(std::size_t i) {
        const auto& records = run(i).records();
        return records.acked() == records.made() && views(i).admitted == records.made() &&
               views(i).view->actual() == run(i).local()->state();
    }

    /// Under "always": the root committed every operation of a pack's history, and the pack holds the committed state.
    bool committed(std::size_t i) {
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
        require(field.node(i).status() == tet::test::Node::Status::Loaded && field.node(i).partial(),
                "every device plays");

    for (const auto i : {Pat, Quin})
        field.set(i, "button", 0);

    field.set(Pat, "battery", 80);
    field.set(Quin, "battery", 10);
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
    field.pass(5000ms);
    require(field.pack(Pat, "docked") == 0 && field.pack(Quin, "docked") == 0, "far chargers dock nobody");
    require(!field.input(Pat, "enter_charger:0"), "no button makes an arrival");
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
    require(field.input(ChargerA, "guard"), "A guards");
    field.pass(2000ms);
    const auto warden = field.pack(ChargerA, "warden");
    require(warden == mac(ChargerA) && field.input(Pat, "watch") && field.pack(Pat, "ward") == warden,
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
    require(field.pack(Pat, "undocked") == 1 && field.pack(Pat, "parted") == 0,
            "Pat undocks when A is far, by the first arm");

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
    require(field.pack(Pat, "returns") == 1 && field.pack(Quin, "returns") == 0, "a second arrival takes the second arm");

    // Pat walks out of everyone's reach but the root's: B is not heard for the leave time.
    field.move(Pat, {5, 0});
    field.pass(6000ms);
    require(field.pack(Pat, "undocked") == 2 && field.pack(Pat, "parted") == 1,
            "a charger not heard for 4 s left, by the second arm after a return");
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

    // The root replays every device's records as the device played them: what it read is in each record. A pause
    // closes each pack's open run of tick firings, which it holds in RAM until then.
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.pause(local); });

    for (const auto i : {ChargerA, ChargerB, Pat, Quin})
        require(field.settle([&] { return field.agreed(i); }), "the root's actual view is the device as played");

    require(field.run(Quin).publications()._sent == 0, "no device publishes; no publication carries a neighborhood value");

    for (std::size_t i = 0; i < Count; ++i)
        require(field.node(i).error() == std::nullopt, "nobody failed");

    std::cout << "full-root neighborhood: Pat charge " << field.pack(Pat, "charge") << ", shots "
              << field.pack(Pat, "shots") << ", " << field.views(Pat).admitted << " records\n";
}

/// Pat's play, its ticks merging or not: its rendered state at the end, the records it sent and the flash its journal
/// wrote.
struct Played {
    std::string state;
    std::uint32_t records = 0;
    std::size_t bytes = 0;
};

/// Opens the run with Pat's ticks merging or not and starts it.
void open(Field& field, bool merging) {
    field.act(Root, [&](tet::test::Node& n, std::uint64_t local) { n.create_session(field.setup, local); });
    field.pass(3000ms);

    for (const auto i : {Pat, Quin}) {
        field.set(i, "button", 0);
        field.set(i, "battery", 80);
    }

    // A test knob: whether the pack's ticks merge (tet/docs/neighborhood-interactions.md#tick-merging); under "always"
    // they never do.
    if (!field.node(Pat).full())
        const_cast<tet::test::Node::PartialRun&>(field.run(Pat)).local()->merging = merging;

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

/// Pat's play in the root's reach by `script`. Its state is taken at the end, then the root holds everything it made
/// and its actual view agrees: merged runs replay on the root as their firings did on the pack.
Played play(bool merging, const Script& script) {
    archive = archive_root / ((merging ? "merged-" : "plain-") + script.name);
    Field field;
    open(field, merging);
    const auto written = field.resident(Pat).journal.bytes_written;
    Played out;

    field.pass(script.alone);
    field.move(Pat, {1, 5});
    field.pass(script.docked);
    field.move(Pat, {5, 0});
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.pause(local); });
    field.pass(script.paused);
    require(field.run(Pat).local()->merged() == 0, "a pause closes the open run");
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });

    for (int round = 0; round < script.rounds; ++round) {
        field.set(Pat, "button", 1);
        field.pass(3000ms);
        field.set(Pat, "button", 0);
        field.pass(27'000ms);
    }

    out.state = field.shown(Pat);
    out.bytes = field.resident(Pat).journal.bytes_written - written;
    require(field.node(Pat).error() == std::nullopt, "Pat plays on");
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.pause(local); });
    require(field.settle([&] { return field.agreed(Pat); }), "the root replays Pat's records as played");
    out.records = field.run(Pat).records().made();
    return out;
}

/**
 * Pat and charger A walk out of the root's reach together, and Pat plays there for `minutes`: 30 s at the charger and
 * 90 s away from it, holding the trigger 3 s every 30 s. Its journal holds every record unsent; back in reach, it
 * sends them all and the root's actual view agrees. Returns the records it made out of reach.
 */
std::uint32_t out_of_reach(int minutes) {
    archive = archive_root / "out-of-reach";
    Field field;
    open(field, true);
    field.pass(2000ms);
    field.move(ChargerA, {0, 30});
    field.move(Pat, {0, 35});
    field.pass(5000ms);
    const auto acked = field.run(Pat).records().acked();

    for (int cycle = 0; cycle < 2 * minutes; ++cycle) {
        field.move(Pat, {0, cycle % 4 == 0 ? 31.0 : 35.0});

        for (int second = 0; second < 30; ++second) {
            field.set(Pat, "button", second < 3 ? 1 : 0);
            field.pass(1000ms);
        }
    }

    const auto made = field.run(Pat).records().made();
    require(field.node(Pat).error() == std::nullopt && field.run(Pat).records().acked() == acked && made > acked + 10,
            "Pat plays on out of reach, and the root acknowledges nothing");

    field.move(ChargerA, {0, 5});
    field.move(Pat, {5, 0});
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.pause(local); });
    require(field.settle([&] { return field.agreed(Pat); }), "back in reach, Pat sends every record and the root agrees");
    return made - acked;
}

/**
 * The partial-root merging property test (partial_tick_tests) under a full root: two fields play the same random steps,
 * Pat's ticks merging in one and not in the other; Pat's state is equal after every step, and at the end each root's
 * actual view of Pat is Pat's state. A step is a second of play after one of: nothing, the trigger pressed or released,
 * Pat walking up to charger A or away, `check`, `draw`, or a 2 s pause. Returns the records of each.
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
    }

    // Paused, nothing more fires, and each root replays what Pat made.
    for (auto& field : fields) {
        field->act(Root, [](tet::test::Node& n, std::uint64_t local) { n.pause(local); });
        field->pass(5000ms);
        require(field->settle([&] { return field->agreed(Pat); }), "the root replays Pat's records to its state");
        require(field->run(Pat).local()->merged() == 0, "nothing is left in RAM");
    }

    require(fields[0]->views(Pat).view->actual() == fields[1]->views(Pat).view->actual(),
            "both roots replay Pat to the same state");
    return {fields[0]->run(Pat).records().made(), fields[1]->run(Pat).records().made()};
}

void merged_runs() {
    std::uint32_t merged_records = 0, plain_records = 0;
    constexpr std::uint64_t seeds = 20;

    for (std::uint64_t seed = 1; seed <= seeds; ++seed) {
        const auto [merged, plain] = random_play(seed);
        merged_records += merged;
        plain_records += plain;
    }

    std::cout << "full-root merging property: " << seeds << " seeds of 30 random steps equal at every step and in "
              << "the root's replay; " << merged_records << " records merged against " << plain_records << "\n";
}

void measured_runs() {
    const Script short_play{.name = "short", .alone = 20'000ms, .docked = 10'000ms, .paused = 5000ms, .rounds = 1};
    const auto merged = play(true, short_play);
    const auto plain = play(false, short_play);
    std::cout << "full-root merging, " << short_play.seconds() << " s with a pause: merged " << merged.records
              << " records, unmerged " << plain.records << "\n  " << merged.state << "\n";
    require(merged.state == plain.state, "merged and unmerged play end in the same state");
    require(merged.records * 3 < plain.records, "merging makes far fewer records");

    // As partial_packs_schwi_tests measures a pack under a partial root: a minute alone, a minute at the charger, a pause,
    // three minutes with the trigger held 3 s every 30 s.
    const Script packs{.name = "packs", .alone = 60'000ms, .docked = 60'000ms, .paused = 10'000ms, .rounds = 6};
    const auto long_merged = play(true, packs);
    const auto long_plain = play(false, packs);

    for (const auto& [name, use] : {std::pair{"merged", long_merged}, std::pair{"unmerged", long_plain}})
        std::cout << "  " << name << ", " << packs.seconds() << " s: " << use.records << " records, " << use.bytes
                  << " B of flash, " << use.bytes * 3600 / packs.seconds() << " B/h\n";

    // 1,168 B against 4,688 B: every `E` and `C` holds the session clock again, 4 B each.
    require(long_merged.bytes * 3 < long_plain.bytes, "merged runs write far less flash");

    constexpr int minutes = 10;
    std::cout << "full-root pack out of the root's reach for " << minutes << " min: " << out_of_reach(minutes)
              << " records sent once back\n";
}

/**
 * The organizer's live view over the root's console (tet/docs/console-library.md#live-views): every device with its
 * values, field descriptions, and the encounters the root admitted, which place Pat at charger A and then away.
 */
void console_views() {
    archive = archive_root / "console";
    Field field;
    const auto check = [](bool ok, const std::string& what) {
        if (!ok)
            std::cerr << "failed: " << what << "\n";

        require(ok, "the console's views");
    };
    const auto query = [&](const std::string& command) {
        const auto& root = field.resident(Root);
        const auto reply = tet::views_query(field.node(Root).partial(), mac(Root), command, root.local());
        check(reply && reply->size() < 2048, "a bounded reply");
        return *reply;
    };
    const auto refused = [&](const std::string& command) {
        try {
            query(command);
        } catch (const std::runtime_error&) {
            return true;
        }

        return false;
    };

    check(!tet::views_query(field.node(Root).partial(), mac(Root), "status", 0), "other commands are not queries");
    check(refused("device 0"), "no views before a run loads");
    open(field, true);
    field.pass(5000ms);
    field.move(Pat, {1, 5});
    check(field.settle([&] { return field.pack(Pat, "docked") == 1; }), "Pat docks at A");
    const auto arrival = std::format("{:x}.{:x}.e.", mac(Pat), mac(ChargerA));
    check(field.settle([&] { return query("encounters 0").find(arrival) != std::string::npos; }),
          "the root admits Pat's arrival");

    // The root itself, then the four devices, then the end.
    const auto root = query("device 0");
    check(root.starts_with("TET OK device 5 20000000000 0 root 0 0 0 "), "index 0 is the root: " + root);
    check(query("device 5") == "TET OK device 5 0", "an index past the devices ends the list");
    check(refused("device") && refused("device x") && refused("device 1 2"), "malformed queries are refused");

    std::string pat;

    for (std::size_t i = 1; i < 5; ++i) {
        const auto line = query("device " + std::to_string(i));
        std::istringstream in(line.substr(std::string("TET OK device 5 ").size()));
        std::string id, type, kind, admitted, heard, broken, values;
        check(static_cast<bool>(in >> id >> type >> kind >> admitted >> heard >> broken >> values), line);
        check(kind == "member" && broken == "0" && heard != "-" && std::stoull(heard, nullptr, 16) < 10'000,
                "a member heard lately: " + line);

        if (std::stoull(id, nullptr, 16) == mac(Pat)) {
            pat = values;
            check(std::stoul(admitted, nullptr, 16) == field.views(Pat).admitted && field.views(Pat).admitted > 0,
                  "Pat's records admitted");
        }
    }

    check(!pat.empty() && pat.find('/') == std::string::npos, "Pat's values, with no drift: " + pat);
    const auto pack_class = field.views(Pat).class_index;
    const auto fields = query("fields " + std::to_string(pack_class));
    check(fields.starts_with("TET OK fields " + std::to_string(pack_class) + " "), fields);
    check(std::ranges::count(fields, ',') + 1 == std::ranges::count(pat, ',') + 1, "a description per value");
    check(refused("fields 1f"), "no class the root has not loaded");

    // Pat entered A; the log holds it with A's id and the session clock.
    const auto entered = query("encounters 0");
    std::cout << "console views: " << entered << "\n";
    check(entered.find(arrival) != std::string::npos, "Pat entering A is logged: " + entered);

    std::istringstream header(entered.substr(std::string("TET OK encounters ").size()));
    std::string newest, oldest;
    header >> newest >> oldest;
    check(oldest == "1", "the log keeps the oldest while not full");
    check(query("encounters " + newest) == "TET OK encounters " + newest + " 1 -", "nothing after the newest");

    // Pat walks back out of A's reach: it leaves A, after what the organizer read last.
    field.move(Pat, {5, 0});
    const auto departure = std::format("{:x}.{:x}.l.", mac(Pat), mac(ChargerA));
    check(field.settle([&] { return query("encounters " + newest).find(departure) != std::string::npos; }),
          "Pat leaving A is logged after what the organizer read: " + query("encounters 0") + " undocked " +
              std::to_string(field.pack(Pat, "undocked")));

    // A restarted root replays its archive in admission order, so its log numbers the same encounters the same: the
    // organizer's page, which reads only what is newer than it has, stays right (admin/docs/live-view.md).
    const auto log = [&] {
        std::vector<std::string> entries;
        std::uint64_t last = 0;

        for (;;) {
            std::istringstream in(query(std::format("encounters {:x}", last)).substr(18));
            std::string top, first, list;
            in >> top >> first >> list;

            if (list == "-")
                return std::pair{std::stoull(top, nullptr, 16), entries};

            for (std::size_t start = 0, end = 0; end != std::string::npos; start = end + 1) {
                end = list.find(',', start);
                entries.push_back(list.substr(start, end - start));
            }

            last = std::stoull(entries.back().substr(0, entries.back().find('.')), nullptr, 16);
        }
    };
    const auto [before, kept] = log();
    check(before >= 2 && kept.size() == before, "the log holds every encounter so far");
    field.restart(Root);
    check(field.settle([&] {
        try {
            return log().first >= before;
        } catch (const std::runtime_error&) {
            return false; // no views until the run loads again
        }
    }),
          "the restarted root replays its encounters");
    const auto again = log().second;
    check(std::equal(kept.begin(), kept.end(), again.begin()),
          "the same encounters under the same numbers after a restart");
}

/// The encounter log alone (`partial::EncounterLog`): numbered from 1, the newest 64 kept, older ones overwritten and
/// told by `oldest`, so a reader that fell further behind sees the gap in the numbers.
void encounter_log() {
    using Log = tet::partial::EncounterLog;
    Log log;
    require(log.newest() == 0 && log.oldest() == 0, "an empty log");

    for (std::uint32_t i = 1; i <= 100; ++i)
        log.add(mac(Pat), 0x020000000000ULL + i, i % 2 ? Log::Kind::Enter : Log::Kind::Leave, i * 10);

    require(log.newest() == 100 && log.oldest() == 100 - Log::capacity + 1, "the newest 64 kept after wrapping");

    for (auto n = log.oldest(); n <= log.newest(); ++n) {
        const auto& entry = log.at(n);
        require(entry.number == n && entry.neighbor == 0x020000000000ULL + n && entry.made == n * 10,
                "each kept entry under its own number, whole ids included");
    }

    // Two logs fed the same admissions in the same order, as a restarted root replays them, number them alike.
    Log replayed;

    for (std::uint32_t i = 1; i <= 100; ++i)
        replayed.add(mac(Pat), 0x020000000000ULL + i, i % 2 ? Log::Kind::Enter : Log::Kind::Leave, i * 10);

    for (auto n = log.oldest(); n <= log.newest(); ++n)
        require(replayed.at(n) == log.at(n), "a replay numbers the same");
}

/**
 * Ticks under remoteReconciliation "always" (full-ticks; tet/docs/neighborhood-interactions.md#remote-reconciliation):
 * each firing is its own operation, replayed by the root in commit order. Pat fires out of the root's reach while the
 * root empties its charge in Pat's history: the firings after the empty are refused at commit and do nothing, and Pat
 * adopts the committed state.
 */
void always_ticks(const std::vector<std::uint8_t>& ticks) {
    archive = archive_root / "always";
    Field field(ticks, {"base", "pack", "pack", "pack", "pack"});
    open(field, true);
    field.set(Pat, "button", 1);
    field.pass(5000ms);
    require(field.history(Pat, Pat).progress().received[1] >= 4, "each firing is its own operation");

    field.move(Pat, {0, 35});
    field.pass(2000ms);
    constexpr bayou::SessionGame::Payload empty{1}; // The code of the pack's first event, "empty".
    auto emptied = bayou::Result::Invalid;
    field.act(Root,
              [&](tet::test::Node& n, std::uint64_t local) { emptied = n.submit(field.owner(Pat), empty, local); });
    require(emptied == bayou::Result::Applied, "the root empties Pat's charge in its history");
    field.pass(5000ms);
    const auto shots = field.pack(Pat, "shots");

    field.move(Pat, {5, 0});
    require(field.settle([&] { return field.committed(Pat); }), "the root commits Pat's history and Pat adopts it");
    require(field.pack(Pat, "charge") == 0, "the empty holds");
    require(field.pack(Pat, "shots") < shots, "a firing refused at commit does nothing");
    std::cout << "ticks under always: " << shots << " shots on the pack, " << field.pack(Pat, "shots")
              << " committed\n";
}

/**
 * The encounter events of a game that runs as a `FullRun` (full-ticks, under remoteReconciliation "always"): Pat docks
 * at charger A and leaves it, and both events record A's whole 6-byte id, which the root commits. `Interactions::meet`
 * once kept the leaving neighbors in 32-bit words, so the leave recorded 1 for 020000000001.
 */
void always_encounters(const std::vector<std::uint8_t>& ticks) {
    archive = archive_root / "always-encounters";
    Field field(ticks);
    open(field, true);
    field.pass(5000ms);
    field.move(Pat, {1, 5});
    require(field.settle([&] { return field.pack(Pat, "station") == mac(ChargerA); }),
            "Pat docks at A under always, its station A's whole id");
    field.move(Pat, {5, 0});
    require(field.settle([&] { return field.pack(Pat, "left") == mac(ChargerA); }),
            "Pat leaves A under always, the onLeave event naming A's whole id");
    require(field.settle([&] { return field.committed(Pat); }), "the root commits Pat's history");
    require(field.pack(Pat, "left") == mac(ChargerA), "and the committed leave names A whole");
    std::cout << "encounters under always: left " << std::hex << field.pack(Pat, "left") << std::dec << "\n";
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: full_neighbor_schwi_tests <bayou-js-dir>");
    char pattern[] = "/tmp/tet-full-neighbor-XXXXXX";
    const char* directory = mkdtemp(pattern);
    require(directory != nullptr, "a temporary archive directory");
    archive_root = directory;
    package = read_package(argv[1], "full-charging");
    encounter_log();
    always_ticks(read_package(argv[1], "full-ticks"));
    always_encounters(read_package(argv[1], "full-ticks"));
    walk();
    console_views();
    merged_runs();
    measured_runs();
    std::filesystem::remove_all(archive_root);
    std::cout << "Neighborhood interactions under a full root passed\n";
}
