// The partial-packs example through Node over the Schwi radio (docs/rules.md and
// docs/screens.md): packs drain every second of game time and recharge while an open charger is near, their trigger
// and battery come from the hardware's readings through the poll function, a pause stops the ticks without making up
// its periods afterwards, and the base's storm warning shields the packs whose battery holds. It measures a pack's
// journal over five minutes with its ticks merging and not (docs/storage.md). With a
// ghost, packs walk up to the charger to buy charge (`sale`, loss), one walks off before its offer is heard and loses
// its points at the give-up time, and a beaming pack traps the ghost's ectoplasm (`trap`, doubling); each side journals
// its ending, which stays on the device (docs/storage.md).
#include "bricks/tet/node.hpp"
#include "support/recording_hardware.hpp"
#include "support/schwi_common.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <random>
#include <string>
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
using Node = tet::test::BasicNode<>;
using Status = Node::Status;

enum : std::size_t { Root, Charger, Pat, Quin, Ghost, Tent };

/// The class each device declares.
constexpr const char* classes[] = {"game", "charger", "pack", "pack", "ghost", "tent"};

std::vector<std::uint8_t> package;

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
    SchwiTransport transport;
    std::unique_ptr<Router> router;
    std::unique_ptr<Node> node;
    std::size_t frames = 0, bytes = 0; ///< Frames this resident sent and their bytes, Flood's rebroadcasts not included.
    double air = 0;                    ///< Their airtime in µs (`air_us`).

    explicit Resident(std::size_t i)
        : index(i), skew(1000 + 333'333 * i), random(i),
          transport(SchwiAddress{.value = static_cast<std::uint8_t>(i + 1)}) {
        boot();
        transport.register_callback([this](Packet packet) { router->handle_packet(packet); });
    }

    void boot() {
        node.reset();
        router = std::make_unique<Router>(transport, Router::Config{.ttl = tet::fixed_flood_ttl});
        node = std::make_unique<Node>(
            Node::Storage{.journal = &journal, .first_library = &first, .second_library = &second}, mac(index),
            "generic", classes[index], Router::max_payload_size, index == Root, [this] { return random(); });
        node->send = [this](const std::vector<std::uint8_t>& bytes, std::uint8_t ttl) {
            count(bytes);
            router->send(packet(bytes), ttl);
        };
        node->send_nearby = [this](const std::vector<std::uint8_t>& bytes) {
            count(bytes);
            router->send(packet(bytes), 1);
        };
        router->register_callback([this](Packet received) {
            node->receive(mac(received.source.value - 1u), received.payload, local(), received.rssi);
        });
    }

    /// A power cut: what is not in flash is lost.
    void restart() {
        booted = now;
        skew = 0;
        boot();
    }

    std::uint64_t local() const {
        return static_cast<std::uint64_t>((now - booted).count()) + skew;
    }

    static Packet packet(const std::vector<std::uint8_t>& bytes) {
        return {.source = {}, .target = SchwiTransport::broadcast_address(), .source_seq = 0, .payload = bytes};
    }

    void count(const std::vector<std::uint8_t>& sent) {
        ++frames;
        bytes += sent.size();
        air += air_us(sent.size());
    }
};

struct State {
    std::unique_ptr<Resident> resident;
};

/// A field where the strength falls 4 dB a metre from −30 dBm and reach ends at 6 m: the example's thresholds make up
/// to 1 m touch and up to 3 m near, with half a metre of hysteresis.
struct Field {
    std::size_t count;
    schwi::Simulation sim{{.radio = {.rssi_from_distance = [](double distance) { return -30.0 - 4 * distance; },
                                     .reachability_threshold = -54.0,
                                     .delivery_delay = 2ms}}};
    std::vector<schwi::TypedDeviceHandle<State>> nodes;
    std::chrono::milliseconds now{0};
    std::uint16_t setup = 1;
    std::optional<std::size_t> off; ///< One that has no power.

    /// The base, the charger and two packs; with more `devices` a ghost, 5 m beyond the base from the charger, and a tent.
    explicit Field(std::size_t devices = 4) : count(devices) {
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

        // The base in the middle, 5 m from the charger and each pack: no pack hears the charger near yet.
        const std::array<schwi::Position, 6> at{{{0, 0}, {0, 5}, {5, 0}, {-5, 0}, {0, -5}, {1, -5}}};

        for (std::size_t i = 0; i < count; ++i) {
            nodes.push_back(sim.add_device(type));
            sim.set_position(nodes[i], at[i]);
        }

        const auto index = tet::decode_package_index(package);
        const tet::Setup plan{.number = 1, .name = "partial-packs", .game = index.name};

        for (std::size_t i = 0; i < count; ++i)
            node(i).library().put(package);

        node(Root).library().put(tet::encode(plan));
    }

    static void bind(schwi::Context& ctx, Resident& resident) {
        resident.now = std::chrono::duration_cast<std::chrono::milliseconds>(ctx.now().time_since_epoch());
        resident.transport.bind(ctx);
    }

    Resident& resident(std::size_t i) {
        return *sim.state(nodes[i]).resident;
    }

    Node& node(std::size_t i) {
        return *resident(i).node;
    }

    void act(std::size_t i, std::function<void(Node&, std::uint64_t)> action) {
        now += 5ms;
        sim.at(now, nodes[i], Act{.run = [this, i, action](std::uint64_t local) { action(node(i), local); }});
        sim.run_until(schwi::Simulation::TimePoint{now});
    }

    void pass(std::chrono::milliseconds duration) {
        for (const auto end = now + duration; now < end; now += 20ms) {
            for (std::size_t i = 0; i < count; ++i) {
                if (off == i)
                    continue;

                sim.at(now + 20ms, nodes[i], Act{.run = [this, i](std::uint64_t local) { node(i).poll(local); }});
            }

            sim.run_until(schwi::Simulation::TimePoint{now + 20ms});
        }
    }

    /// A pack's hardware reading changes, and the hardware says so.
    void set(std::size_t i, const std::string& reading, std::int32_t value) {
        node(i).hardware().set(reading, value);
    }

    void move(std::size_t i, schwi::Position to) {
        sim.set_position(nodes[i], to);
    }

    bool input(std::size_t i, const std::string& name) {
        bool applied = false;
        act(i, [&](Node& n, std::uint64_t local) { applied = n.input(name, local); });
        return applied;
    }

    std::string shown(std::size_t i) {
        act(i, [](Node& n, std::uint64_t local) { n.tick(local); });
        return node(i).hardware()._shown.value_or("");
    }

    /// A pack's state word, by its name in the render.
    std::uint32_t pack(std::size_t i, const std::string& word) {
        const auto text = shown(i);
        const auto at = text.find(word + "=");
        require(at != std::string::npos, "the pack renders the word");
        return static_cast<std::uint32_t>(std::stoul(text.substr(at + word.size() + 1)));
    }
};

/// What one device's journal holds of the session: game records, `C` records, `T` clock saves, and bytes with Chronicler's
/// 3-byte overhead per record.
struct Usage {
    std::size_t records = 0, runs = 0, clocks = 0, bytes = 0;
};

Usage usage(Node& node) {
    Usage out;
    node.device().journal().log().iterate(
        [](const auto&, std::span<const std::uint8_t> bytes, void* raw) {
            auto& usage = *static_cast<Usage*>(raw);
            usage.bytes += bytes.size() + 3;
            usage.records += bytes[0] != 'S' && bytes[0] != 'K' && bytes[0] != 'T';
            usage.runs += bytes[0] == 'C';
            usage.clocks += bytes[0] == 'T';
            return true;
        },
        &out, bricks::chronicler::Chronicler::IterationScope::CurrentSession,
        bricks::chronicler::Chronicler::IterationOrder::OldestFirst);
    return out;
}

/// Whether `value` is within one of `expected`: a tick at a whole second may fall either side of a 20 ms poll.
bool about(std::uint32_t value, std::uint32_t expected) {
    return value + 1 >= expected && value <= expected + 1;
}

void play() {
    Field field;
    field.set(Pat, "battery", 80);
    field.set(Quin, "battery", 10);
    field.act(Root, [&](Node& n, std::uint64_t local) { n.create_session(field.setup, local); });
    field.pass(3000ms);

    for (std::size_t i = 0; i < field.count; ++i)
        require(field.node(i).status() == Status::Loaded && field.node(i).partial(), "every device plays");

    require(field.pack(Pat, "charge") == 60, "nothing drains before the session starts");

    // The air is measured from the start, after the download.
    const auto started = field.now;
    std::vector<std::array<double, 3>> before;

    for (std::size_t i = 0; i < field.count; ++i) {
        const auto& resident = field.resident(i);
        before.push_back({static_cast<double>(resident.frames), static_cast<double>(resident.bytes), resident.air});
    }

    field.act(Root, [](Node& n, std::uint64_t local) { n.start(local); });
    field.pass(10'000ms);
    require(about(field.pack(Pat, "charge"), 50) && about(field.pack(Quin, "charge"), 50), "one a second drained");

    // Pat walks up to the charger: ten a second, less the drain.
    field.move(Pat, {1, 5});
    field.pass(3000ms);
    const auto docked = field.pack(Pat, "charge");
    field.pass(5000ms);
    require(about(field.pack(Pat, "charge"), docked + 45), "nine a second at the charger");

    // The trigger held: the beam fires each second, five charge a shot. Released, it goes idle.
    field.set(Pat, "button", 1);
    field.pass(3000ms);
    require(field.pack(Pat, "beam") == 1 && about(field.pack(Pat, "shots"), 3), "the beam fires while held");
    field.set(Pat, "button", 0);
    field.pass(2000ms);
    require(field.pack(Pat, "beam") == 0, "idle once released");
    const auto shots = field.pack(Pat, "shots");

    // The battery, clamped to its range by the poll function.
    field.set(Pat, "battery", 150);
    require(field.input(Pat, "check") && field.pack(Pat, "cell") == 100, "the battery, clamped");

    // Paused for 10 s: no tick, and none made up at resume.
    field.move(Pat, {5, 0});
    field.pass(5000ms);
    field.act(Root, [](Node& n, std::uint64_t local) { n.pause(local); });
    field.pass(1000ms);
    const auto paused = field.pack(Quin, "charge");
    field.pass(10'000ms);
    require(field.pack(Quin, "charge") == paused, "no tick while paused");
    field.act(Root, [](Node& n, std::uint64_t local) { n.start(local); });
    field.pass(3000ms);
    require(about(field.pack(Quin, "charge"), paused - 3), "ticks go on from the resume, nothing made up");
    require(field.pack(Pat, "shots") == shots, "no shot without the trigger");

    // Quin warns of a storm: the base pushes a timeline event for every pack, and a pack shields itself only if its
    // battery holds.
    require(field.input(Quin, "alarm"), "Quin warns");
    field.pass(5000ms);
    require(field.pack(Pat, "shielded") == 1, "Pat's battery holds");
    require(field.pack(Quin, "shielded") == 0, "Quin's does not");

    for (std::size_t i = 0; i < field.count; ++i)
        require(field.node(i).error() == std::nullopt, "nobody failed");

    // What each device sent in the whole scenario, per minute; Flood's rebroadcasts not included.
    const auto minutes = static_cast<double>((field.now - started).count()) / 60'000.0;
    std::cout << "play, per device per minute over " << (field.now - started).count() / 1000
              << " s from the start (frames, bytes, airtime ms):";

    for (std::size_t i = 0; i < field.count; ++i) {
        const auto& resident = field.resident(i);
        std::cout << " " << i << "=" << static_cast<int>((resident.frames - before[i][0]) / minutes) << "/"
                  << static_cast<int>((resident.bytes - before[i][1]) / minutes) << "/"
                  << static_cast<int>((resident.air - before[i][2]) / minutes / 1000);
    }

    std::cout << "\n";
}

/// A device's state word `word`, as its own play holds it.
std::uint32_t word(Field& field, std::size_t i, std::size_t word) {
    return field.node(i).partial()->local()->value(word);
}

/// The endings of transaction `type` by `role` that ended with `ending`, as the devices journal them; all with no type.
std::size_t reports(Field& field, std::uint8_t type = 0, tet::bayou::TransactionRole role = {},
                    tet::partial::Ending ending = {}) {
    std::size_t count = 0;

    for (std::size_t i = 0; i < field.count; ++i) {
        if (i == Root)
            continue;

        field.node(i).device().journal().records([&](const auto&, std::span<const std::uint8_t> bytes, std::size_t) {
            if (bytes[0] != tet::partial::LocalRecords::request_kind)
                return true;

            const auto request = tet::partial::LocalRecords::request<tet::partial::Outbox::Request>(bytes);
            const auto data = std::span(request.data).first(std::min(request.data.size(), tet::partial::Report::bytes));
            const auto report =
                request.type == tet::partial::Report::type ? tet::partial::Report::decode(data) : std::nullopt;
            count += report &&
                     (type == 0 || (report->transaction == type && report->role == role && report->ending == ending));
            return true;
        });
    }

    return count;
}

/// A root whose power is cut while nobody is in reach goes on from about where it stopped, each time, and moves on once
/// it meets the devices, which played meanwhile. Their clocks never go back, and everything they did counts.
void lonely_root() {
    Field field;

    for (const auto i : {Pat, Quin}) {
        field.set(i, "button", 0);
        field.set(i, "battery", 80);
    }

    field.act(Root, [&](Node& n, std::uint64_t local) { n.create_session(field.setup, local); });
    field.pass(3000ms);
    const auto start = [&] { field.act(Root, [](Node& n, std::uint64_t local) { n.start(local); }); };
    const auto restart = [&](std::size_t i) { field.act(i, [&](Node&, std::uint64_t) { field.resident(i).restart(); }); };
    const auto session = [&](std::size_t i) {
        field.resident(i).now = field.now;
        return field.node(i).device().session_time(field.resident(i).local());
    };
    const auto game = [&](std::size_t i) {
        field.resident(i).now = field.now;
        return field.node(i).device().game_time(field.resident(i).local());
    };
    std::array<std::uint32_t, 4> last{};
    const auto watch = [&](std::chrono::milliseconds duration) {
        for (const auto end = field.now + duration; field.now < end; field.pass(500ms)) {
            for (const auto i : {Charger, Pat, Quin}) {
                require(session(i) + 1000 >= last[i], "a device's clock never goes back");
                last[i] = session(i);
            }
        }
    };
    const auto agree = [&] {
        for (const auto i : {Charger, Pat, Quin}) {
            const auto apart = static_cast<std::int64_t>(session(i)) - session(Root);
            const auto game_apart = static_cast<std::int64_t>(game(i)) - game(Root);
            require(std::abs(apart) < 1000 && std::abs(game_apart) < 1000, "one clock and one game time");
            require(field.node(i).device().clock()._synchronized, "known to all");
            const auto& state = field.node(i).device().state();
            const auto& roots = field.node(Root).device().state();
            require(state.seq == roots.seq && state.session == roots.session && state.timeline == roots.timeline,
                    "one timeline");
        }

        for (std::size_t i = 0; i < field.count; ++i)
            require(!field.node(i).error() && field.node(i).problem().empty(), "nobody failed");
    };

    start();
    watch(20'000ms);

    for (std::uint32_t round = 1; round <= 3; ++round) {
        // The devices go on elsewhere: Pat buys, its ticks drain Quin, Quin warns of a storm.
        field.move(Charger, {1000, 5});
        field.move(Pat, {1005, 5});
        field.move(Quin, {1005, 8});
        const auto stopped = session(Root);
        constexpr int cuts = 3;
        field.off = Root;
        watch(90'000ms);
        field.off.reset();

        for (int cut = 0; cut < cuts; ++cut) {
            restart(Root);
            watch(3000ms);
            start();
            watch(5000ms);
            require(field.node(Root).device().active(), "the root plays on");
        }

        require(session(Root) >= stopped && session(Root) < stopped + cuts * 22'000, "its clock moves on by seconds");
        require(field.input(Quin, "alarm"), "Quin warns");
        field.move(Pat, {1001, 5});
        watch(5000ms);
        require(round > 2 || field.input(Pat, "buy"), "Pat buys");
        watch(5000ms);
        require(session(Pat) > session(Root) + 30'000, "the devices' clocks are later");
        const auto latest = session(Pat);

        // One of them reboots just before they meet, knowing the time only from the others.
        if (round == 2) {
            restart(Quin);
            last[Quin] = 0;
        }

        field.move(Charger, {0, 5});
        field.move(Pat, {1, 5});
        field.move(Quin, {-5, 0});
        watch(40'000ms);
        require(session(Root) >= latest + 39'000 && session(Root) < latest + 42'000, "the root moves to theirs");
        require(field.node(Root).device().active(), "and plays on");
        agree();
        require(field.node(Root).partial()->root()->timeline_events() == round, "each warning once");
        require(field.pack(Pat, "shielded") == 1 && field.pack(Quin, "shielded") == 1, "the storm reached all");

        const auto shots = field.pack(Pat, "shots");
        field.set(Pat, "button", 1);
        watch(3000ms);
        field.set(Pat, "button", 0);
        require(about(field.pack(Pat, "shots"), shots + 3), "the ticks go on");
    }

    // The charger stays away while all others' power is cut: it comes back with a clock later than anyone's.
    field.move(Charger, {1000, 5});
    watch(60'000ms);

    for (const auto i : {Root, Pat, Quin}) {
        restart(i);
        last[i] = 0;
    }

    watch(4000ms);
    start();
    watch(10'000ms);
    const auto behind = session(Root);
    field.move(Charger, {0, 5});
    watch(10'000ms);
    agree();
    require(session(Root) >= behind + 9000, "the clock went on");

    // All at once, with nobody who knows the time.
    const auto stopped = session(Root);

    for (std::size_t i = 0; i < field.count; ++i) {
        restart(i);
        last[i] = 0;
    }

    watch(4000ms);
    require(session(Root) < stopped + 20'000, "seconds again");
    start();
    watch(10'000ms);
    agree();

    // The next session begins with a clock of its own.
    field.act(Root, [&](Node& n, std::uint64_t local) { n.create_session(field.setup, local); });
    last = {};
    field.pass(3000ms);
    start();
    watch(10'000ms);
    agree();
    require(session(Root) < 20'000, "which starts over");
    require(field.pack(Quin, "charge") < 60 && field.input(Quin, "alarm"), "and is played");
}

/// The organizer's changes of a class's runtime params, which a rule gives and guards by, under a partial root.
void params() {
    Field field(6);
    field.act(Root, [&](Node& n, std::uint64_t local) { n.create_session(field.setup, local); });
    field.pass(5000ms);
    const auto change = [&](const char* name, std::uint32_t value) {
        field.act(Root, [&](Node& n, std::uint64_t local) { n.change(name, value, local); });
        field.pass(3000ms);
    };

    change("tent.prize", 3);
    field.act(Root, [](Node& n, std::uint64_t local) { n.start(local); });
    field.pass(3000ms);
    require(field.input(Tent, "pay") && field.shown(Tent) == "paid=3", "the value from before the start");
    require(!field.input(Tent, "pay") && field.shown(Tent) == "paid=3", "enough by its guard");
    change("tent.most", 3);
    require(field.input(Tent, "pay") && field.shown(Tent) == "paid=6", "the guard follows the change");
    change("tent.most", 5);
    require(!field.input(Tent, "pay"), "and the next");
}

/// Packs walk up to the charger and buy; one walks off before its offer is heard; a beaming pack traps the ghost.
void trade() {
    using Role = tet::bayou::TransactionRole;
    using Ending = tet::partial::Ending;
    constexpr std::uint8_t trap = 1, sale = 2; // Coded in the order the classes are read.
    enum : std::size_t { Busted = 1, Charge = 3, Points = 4, Trapped = 7, Stock = 1, Till = 2, Soul = 1 };

    Field field(5);
    field.set(Pat, "battery", 80);
    field.act(Root, [&](Node& n, std::uint64_t local) { n.create_session(field.setup, local); });
    field.pass(3000ms);

    for (std::size_t i = 0; i < field.count; ++i)
        require(field.node(i).status() == Status::Loaded && field.node(i).partial(), "every device plays");

    field.act(Root, [](Node& n, std::uint64_t local) { n.start(local); });
    field.pass(2000ms);
    require(!field.input(Pat, "buy"), "no charger near Pat: no sale");

    // Pat walks up to the charger and buys: 10 points for 100 charge, settled within a second.
    field.move(Pat, {1, 5});
    field.pass(3000ms);
    const auto charge = word(field, Pat, Charge);
    require(field.input(Pat, "buy"), "Pat buys at the charger");
    require(word(field, Pat, Points) == 30, "Pat's 10 points are reserved, still in the field until it settles");
    field.pass(1000ms);
    require(word(field, Pat, Points) == 20 && word(field, Pat, Charge) >= charge + 95, "Pat has the charge");
    require(word(field, Charger, Till) == 10 && word(field, Charger, Stock) == 99'900, "the charger has the points");
    field.pass(3000ms);
    require(reports(field, sale, Role::Initiator, Ending::Settled) == 1 &&
                reports(field, sale, Role::Responder, Ending::Settled) == 1,
            "both sides journal their endings");

    // Quin walks up, buys, and walks off out of reach before the offer goes out: its points are lost at the give-up
    // time, the sale being loss; the charger never had them.
    field.move(Quin, {-1, 5});
    field.pass(3000ms);
    require(field.input(Quin, "buy"), "Quin buys");
    field.move(Quin, {-30, 0});
    field.pass(22'000ms);
    require(word(field, Quin, Points) == 20 && word(field, Charger, Till) == 10, "Quin's 10 points are lost");
    field.move(Quin, {-5, 0});
    field.pass(3000ms);
    require(reports(field, sale, Role::Initiator, Ending::GivenUp) == 1, "Quin journals its give-up");

    // Pat, beaming beside the ghost and the charger, wears the ghost down; it hands Pat its ectoplasm.
    field.move(Ghost, {1, 4});
    field.set(Pat, "button", 1);
    field.pass(30'000ms);
    require(word(field, Ghost, Soul) == 0 && word(field, Pat, Trapped) == 1 && word(field, Pat, Busted) == 1,
            "the ghost's ectoplasm went to Pat");
    field.pass(3000ms);
    require(reports(field, trap, Role::Initiator, Ending::Settled) == 1 &&
                reports(field, trap, Role::Responder, Ending::Settled) == 1,
            "both sides journal the trap's endings");

    const auto use = usage(field.node(Pat));
    std::cout << "trade: Pat's journal " << use.records << " game records, " << use.bytes << " B; the devices journal "
              << reports(field) << " endings\n";

    for (std::size_t i = 0; i < field.count; ++i)
        require(field.node(i).error() == std::nullopt, "nobody failed");
}

/// Five minutes of a pack's play, with its ticks merging or not: a minute alone, a minute at the charger, then three
/// alone, the trigger held for 3 s every 30 s. Returns Pat's journal for the session.
Usage measure(bool merging) {
    Field field;
    field.act(Root, [&](Node& n, std::uint64_t local) { n.create_session(field.setup, local); });
    field.pass(3000ms);

    // A test knob: whether the pack's own play merges its ticks (docs/storage.md).
    const_cast<tet::partial::LocalPlay*>(field.node(Pat).partial()->local())->merging = merging;
    const auto before = usage(field.node(Pat));
    field.act(Root, [](Node& n, std::uint64_t local) { n.start(local); });
    field.pass(60'000ms);
    field.move(Pat, {1, 5});
    field.pass(60'000ms);
    field.move(Pat, {5, 0});

    for (int round = 0; round < 6; ++round) {
        field.set(Pat, "button", 1);
        field.pass(3000ms);
        field.set(Pat, "button", 0);
        field.pass(27'000ms);
    }

    require(field.node(Pat).error() == std::nullopt, "Pat plays on");
    auto after = usage(field.node(Pat));
    after.records -= before.records;
    after.runs -= before.runs;
    after.clocks -= before.clocks;
    after.bytes -= before.bytes;
    return after;
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: partial_packs_schwi_tests <partial-packs/package.bin>");
    std::ifstream input(argv[1], std::ios::binary);
    package.assign(std::istreambuf_iterator<char>(input), {});
    play();
    trade();
    params();
    lonely_root();

    // Journal use of one pack over five minutes, extrapolated to an hour.
    const auto merged = measure(true);
    const auto plain = measure(false);

    for (const auto& [name, use] : {std::pair{"merged", merged}, std::pair{"unmerged", plain}})
        std::cout << name << ": " << use.records << " game records (" << use.runs << " C), " << use.clocks << " T, "
                  << use.bytes << " B in 5 min, " << use.bytes * 12 << " B/h\n";

    require(merged.records * 3 < plain.records && merged.bytes * 2 < plain.bytes, "merging saves most records");
    std::cout << "partial-packs over Schwi passed\n";
}
