// The routing game (ts/games/routing-game)
// through Node over the Schwi radio, in the default mode, the full root playing the organizer. The round is Robotabor_v3.1:
// sixteen routers A–P on a 4 × 4 grid, the root in its middle, reaching only the four central
// routers. Each router's setup row matches its persistent name, its letter, and gives its class: a source, a factory or
// the sink. Players are scripted: fifteen trucks, NTAG213 cards labelled with their colour, which their rows match,
// each shuttling one colour along a fixed path of linked routers, until the rocket at E, the sink, is built. Every
// router, the twelve out of the root's reach too, shows the win. A truck's visit is its card's onEnter, one transaction
// with the router. A truck that hops over a missing link crashes for good, and a process cannot finish before its
// duration. The round lasts 900 s, the game's schedule pausing it then; a round whose time runs out unwon is lost, and
// every router refuses visits.
#include "bricks/tet/node.hpp"
#include "bricks/tet/partial/replay.hpp"
#include "support/fake_card.hpp"
#include "support/recording_hardware.hpp"
#include "support/runtime_packages.hpp"
#include "support/schwi_common.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

namespace tet = bricks::tet;
namespace bayou = tet::bayou;
using namespace tet::test;
using Outcome = bayou::Host::Visit::Outcome;

/// Schwi's signal strength as the radio would report it: whole dBm, none if the backend gave none.
std::optional<std::int8_t> dbm(double rssi) {
    if (std::isnan(rssi))
        return std::nullopt;

    return static_cast<std::int8_t>(std::clamp(std::lround(rssi), -128l, 127l));
}

/// The root, then routers A–P.
constexpr std::size_t Root = 0, Count = 17;

constexpr std::size_t router(char letter) {
    return 1 + static_cast<std::size_t>(letter - 'A');
}

std::vector<std::uint8_t> package;

constexpr std::uint64_t mac(std::size_t index) {
    return 0x02'00'00'00'00'00ULL + index;
}

/// Colours as the setup labels them: `None` a router's missing input or output. White cards are left out for now.
enum Colour : std::uint32_t { None, Gray, Blue, Purple, Pink, Red, Orange, Yellow, Green, Brown };
constexpr std::array<const char*, 10> colour_names{"none",   "gray",   "blue",  "purple", "pink",
                                                   "red",    "orange", "yellow", "green", "brown"};

/// The truck capacity: the declared max of a truck's `load`.
constexpr std::uint32_t capacity = 6;

/// One router's process in the round (`processes`, `routers` of default_v3.json).
struct Process {
    std::vector<std::pair<Colour, std::uint32_t>> inputs;
    std::pair<Colour, std::uint32_t> output{None, 0};
    std::uint32_t seconds = 8;
};

std::map<char, Process> round_processes() {
    const Process blue{.inputs = {}, .output = {Blue, 1}}, yellow{.inputs = {}, .output = {Yellow, 1}},
        green{.inputs = {}, .output = {Green, 1}};
    const Process gray{.inputs = {{Blue, 1}}, .output = {Gray, 1}}, orange{.inputs = {{Green, 1}}, .output = {Orange, 1}};
    const Process pink{.inputs = {{Yellow, 1}}, .output = {Pink, 1}};
    return {{'A', pink},
            {'B', green},
            {'C', orange},
            {'D', blue},
            {'E', {.inputs = {{Brown, 2}, {Red, 6}, {Purple, 8}}, .output = {None, 0}, .seconds = 2}},
            {'F', gray},
            {'G', yellow},
            {'H', {.inputs = {{Orange, 1}, {Pink, 1}}, .output = {Purple, 1}}},
            {'I', {.inputs = {{Gray, 1}, {Orange, 1}}, .output = {Red, 1}}},
            {'J', yellow},
            {'K', {.inputs = {{Pink, 1}, {Gray, 1}}, .output = {Brown, 1}}},
            {'L', orange},
            {'M', blue},
            {'N', pink},
            {'O', green},
            {'P', gray}};
}

/// The round's 32 links; each works both ways. The setup tool would expand the setup's network into each router's row;
/// this test writes the rows itself.
constexpr std::array<const char*, 32> links{"AB", "BF", "FE", "EA", "IM", "MN", "JN", "JI", "CD", "DH", "HG",
                                            "KO", "OP", "PL", "LK", "CG", "BD", "HF", "GE", "AC", "AI", "ME",
                                            "NF", "BJ", "MO", "PN", "JL", "KI", "KC", "OG", "PH", "LD"};

/// Router `letter`'s links as its row holds them: a bit per linked router, bit 0 for A, the first of the routers.
std::uint32_t link_mask(char letter) {
    std::uint32_t out = 0;

    for (const auto* link : links) {
        if (link[0] == letter)
            out |= 1u << (link[1] - 'A');
        if (link[1] == letter)
            out |= 1u << (link[0] - 'A');
    }

    return out;
}

struct Act {
    std::function<void(std::uint64_t local_ms)> run;
};

struct Resident {
    std::size_t index;
    std::uint64_t skew;
    std::chrono::milliseconds now{0};
    // As on a device: a 576 KiB journal (docs/storage.md).
    esp_partition_t journal{144 * 4096};
    bricks::tet::MemoryFileStore library_files{64 * 4096};
    std::mt19937_64 random;
    std::unique_ptr<MeshNetwork> network;
    std::unique_ptr<tet::test::Node> node;

    explicit Resident(std::size_t i)
        : index(i), skew(1000 + 333'333 * i), random(i) {
        network = std::make_unique<MeshNetwork>(mac(index), [this] { return local(); });
        node = std::make_unique<tet::test::Node>(
            tet::test::Node::Storage{.journal = &journal, .library = &library_files},
            mac(index), "generic", index == Root ? "game" : "", MeshNetwork::payload_bytes, index == Root,
            [this] { return random(); }, tet::RootType::Full);
        if (index != Root)
            node->set_identifier(std::string(1, static_cast<char>('A' + index - 1)));

        network->serve(*node);
    }

    std::uint64_t local() const {
        return static_cast<std::uint64_t>(now.count()) + skew;
    }
};

struct State {
    std::unique_ptr<Resident> resident;
};

/// A truck card's state as its class lays it out (docs/storage.md): info then state, each by name, then the ring. A
/// number takes one byte, the game's round two.
enum TruckField : std::size_t { CardColour, Duty, Round, Intact = 4, Load, Visits };

/// A visit record of the log: its router (5 bits), game second (16), load on arrival (3) and duty charged (4).
struct Record {
    std::uint32_t where, when, load, duty;
};

/// The visit log, oldest first: a ring of eight 28-bit records at `offset`, after the numbers.
std::vector<Record> records(const bayou::CardImage::Slot& slot, std::size_t offset = Visits) {
    const bayou::ContainerLayout ring{.capacity = 8, .bits = 28, .offset = offset, .max = (1u << 28) - 2};
    std::vector<Record> out;

    for (std::size_t i = 0; i < bayou::container::size(slot.state, ring); ++i) {
        const auto value = static_cast<std::uint32_t>(bayou::container::element(slot.state, ring, i));
        out.push_back({value & 31, (value >> 5) & 0xffff, (value >> 21) & 7, (value >> 24) & 15});
    }

    return out;
}

/// The routers of the visit log, oldest first.
std::vector<std::uint32_t> visits(const bayou::CardImage::Slot& slot, std::size_t offset = Visits) {
    std::vector<std::uint32_t> out;

    for (const auto& record : records(slot, offset))
        out.push_back(record.where);

    return out;
}

/// A truck card and what its last committed visit left on it.
struct Truck {
    Colour colour;
    FakeCard card;
    bayou::CardImage::Slot slot{};

    /// A card the organizer labelled with its colour.
    Truck(Colour colour, std::uint16_t serial) : colour(colour), card(serial, 45) {
        require(bayou::CardStore::write_label(card, {.colour = static_cast<std::uint8_t>(colour), .marking = serial}) ==
                    bayou::CardStore::Status::Ok,
                "the card is labelled");
    }

    std::uint32_t load() const {
        return slot.state[Load];
    }
};

/// What a tap did, as the card shows it: the arrival (none if refused), and whether it unloaded or loaded.
struct Tap {
    std::string arrival;
    bool unloaded = false;
    bool loaded = false;
};

/// A grid 8 m apart, where the strength falls 4 dB a metre from −30 dBm and reach ends at 12.5 m: each router hears its
/// row, column and diagonal neighbors; the root in the middle hears F, G, J and K only.
struct Field {
    schwi::Simulation sim{{.radio = {.rssi_from_distance = [](double distance) { return -30.0 - 4 * distance; },
                                     .reachability_threshold = -80.0,
                                     .delivery_delay = 2ms}}};
    std::vector<schwi::TypedDeviceHandle<State>> nodes;
    std::chrono::milliseconds now{0};
    std::uint16_t setup = 1;
    std::vector<std::unique_ptr<Truck>> trucks;

    explicit Field(const std::map<char, Process>& processes = round_processes(), std::uint32_t round = 900) {
        const auto type = sim.add_device_class(
            [index = std::size_t{0}]() mutable { return State{.resident = std::make_unique<Resident>(index++)}; },
            schwi::on<Act>([](schwi::Context& ctx, State& state, const Act& act) {
                bind(ctx, *state.resident);
                act.run(state.resident->local());
            }),
            schwi::on<schwi::PacketReceived>([](schwi::Context& ctx, State& state, const schwi::PacketReceived& event) {
                bind(ctx, *state.resident);
                state.resident->network->heard(mac(event.source.value), event.payload, dbm(event.rssi));
            }));

        for (std::size_t i = 0; i < Count; ++i) {
            nodes.push_back(sim.add_device(type));
            const auto cell = static_cast<double>(i - 1);
            sim.set_position(nodes[i], i == Root ? schwi::Position{12, 12}
                                                 : schwi::Position{8 * std::fmod(cell, 4), 8 * std::floor(cell / 4)});
        }

        const auto index = tet::decode_package_index(package);
        const auto key = [&](const char* name) {
            const auto found = std::ranges::find(index.keys, std::string_view(name), [](const auto& k) { return k.name; });
            require(found != index.keys.end(), "a routing game setup key");
            return found->key;
        };

        // Every router's row, matched by its name: its class, the round's process, its place among the routers A–P, the
        // setup's list, and its links. The round's numbers:
        // storage capacity 20, one unit of duty a hop, the
        // game-wide value every truck reads, and the round's seconds, after which the schedule pauses the game.
        // Trucks hold `capacity` units, their load's declared max.
        using Row = tet::Setup::Row;
        tet::Setup plan{.number = 1,
                        .name = "routing",
                        .game = index.name,
                        .info = {{.key = key("duty"), .value = 1}, {.key = key("round"), .value = round}}};
        auto& routers = plan.names.emplace_back(tet::Setup::Names{.key = key("routers")});

        for (const auto& [letter, process] : processes)
            routers.names.emplace_back(1, letter);

        for (const auto& [letter, process] : processes) {
            const auto kind = process.inputs.empty() ? "source" : process.output.first == None ? "sink" : "factory";
            Row row{.match = Row::name_match, .name = std::string(1, letter), .class_name = kind};
            const auto value = [&](const std::string& name, std::uint32_t v) {
                row.values.push_back({.key = key(name.c_str()), .value = v});
            };
            value("router", static_cast<std::uint32_t>(letter - 'A'));
            value("links", link_mask(letter));
            value("duration", process.seconds * 1000);

            if (process.output.first != None) {
                value("capacity", 20);
                value("out", process.output.first);
                value("outAmount", process.output.second);
            }

            const auto inputs = kind == std::string_view("sink") ? 3u : kind == std::string_view("factory") ? 2u : 0u;

            for (std::size_t i = 0; i < inputs; ++i) {
                const auto input = i < process.inputs.size() ? process.inputs[i] : std::pair{None, 0u};
                value("in" + std::to_string(i + 1), input.first);
                value("in" + std::to_string(i + 1) + "Amount", input.second);
            }

            plan.rows.push_back(row);
        }

        // A card's row matches its colour, and every colour plays the one truck class.
        for (const auto colour : {Gray, Blue, Purple, Pink, Red, Orange, Yellow, Green, Brown})
            plan.rows.push_back(
                {.match = Row::colour_match, .colour = static_cast<std::uint8_t>(colour), .class_name = "truck"});

        // Trucks 1–15 shuttle (below), 16 crashes.
        const std::array<Colour, 16> colours{Blue,   Blue, Green, Green, Yellow, Yellow, Gray, Gray, Orange,
                                             Orange, Pink, Pink,  Red,   Purple, Brown,  Blue};

        for (std::size_t i = 0; i < colours.size(); ++i)
            trucks.push_back(std::make_unique<Truck>(colours[i], static_cast<std::uint16_t>(i + 1)));

        // Every router was prepared near the root: it has the game and the setup.
        for (std::size_t i = 0; i < Count; ++i) {
            node(i).library().put(package);
            node(i).library().put(tet::encode(plan));
        }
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

    /// A second of the round: every router's one-second `tick` input, then the rest of the second.
    void second() {
        const auto start = now;

        for (std::size_t i = 1; i < Count; ++i)
            act(i, [](tet::test::Node& n, std::uint64_t local) { n.input("tick", local); });

        pass(1000ms - (now - start));
    }

    std::string shown(std::size_t i) {
        act(i, [](tet::test::Node& n, std::uint64_t local) { n.tick(local); });
        return node(i).hardware()._shown.value_or("");
    }

    /// Router `i`'s storage of `colour`, as it renders it (`blue=3/20`, the sink's `blue=3/8`).
    std::uint32_t stock(std::size_t i, Colour colour) {
        const auto text = shown(i);
        const auto word = std::string(" ") + colour_names[colour] + "=";
        const auto at = text.find(word);
        require(at != std::string::npos, "the router stores the colour");
        return static_cast<std::uint32_t>(std::stoul(text.substr(at + word.size())));
    }

    /// Router `i`'s completed runs, as it renders them (`done=3`).
    std::uint32_t completed(std::size_t i) {
        const auto text = shown(i);
        return static_cast<std::uint32_t>(std::stoul(text.substr(text.find(" done=") + 6)));
    }

    bool won(std::size_t i) {
        return shown(i).ends_with(" WON");
    }

    bool lost(std::size_t i) {
        return shown(i).ends_with(" LOST");
    }

    /// One visit of `truck` at router `i`: the card's onEnter decides it, so a tap makes no event of its own. Whether
    /// it committed.
    bool visit(std::size_t i, Truck& truck) {
        bayou::Host::Visit result;
        act(i, [&](tet::test::Node& n, std::uint64_t local) { result = n.visit(truck.card, "tap", local); });

        if (result.outcome == Outcome::Committed)
            truck.slot = result.slot;

        return result.outcome == Outcome::Committed && !result.event_refused;
    }

    /// A tap at router `i`, one visit, and what it did as the card shows it: the arrival by the log and whether the
    /// truck is intact, an unload when a load beyond the duty went, a load when the load grew.
    Tap tap(std::size_t i, Truck& truck) {
        const auto before = truck.slot;
        Tap out;

        if (!visit(i, truck))
            return out;

        pass(100ms);
        // A card that never committed a visit here has no log yet.
        const auto log = before.events ? visits(before) : std::vector<std::uint32_t>{};
        const auto had = before.state[Load];
        out.arrival = before.events && truck.slot.state[Intact] < before.state[Intact] ? "crash"
                      : log.empty()                                     ? "first"
                      : log.back() == i - 1                             ? "stay"
                                                                        : "hop";
        out.loaded = truck.load() > had;
        out.unloaded = truck.load() == 0 && had > (out.arrival == "hop" ? 1u : 0u);

        // A visit that did not crash the truck is recorded: here, at a game second not before the last, its load on
        // arrival and the duty, none on a stay.
        if (out.arrival != "crash") {
            const auto now = records(truck.slot);
            require(!now.empty() && now.back().where == i - 1 && now.back().load == had &&
                        now.back().duty == (out.arrival == "stay" ? 0u : truck.slot.state[Duty]) &&
                        now.back().when >= (before.events && !records(before).empty() ? records(before).back().when : 0) &&
                        now.back().when < 0xffff,
                    "the visit is recorded on the card");
        }

        return out;
    }

    const tet::test::Node::PartialSession& run(std::size_t i) {
        const auto* out = node(i).partial();
        require(out != nullptr, "the default mode plays as a partial session");
        return *out;
    }

    /// Passes time a second at a time until the root agrees with router `i`, for at most two minutes.
    bool settle_agreed(std::size_t i) {
        for (int waited = 0; !agreed(i); ++waited) {
            if (waited >= 120)
                return false;

            pass(1000ms);
        }

        return true;
    }

    /// The root holds every record device `i` made and has acknowledged it, and its view is the device's
    /// state.
    bool agreed(std::size_t i) {
        const auto* device = run(Root).views()->device(mac(i));
        const auto& records = run(i).records();
        return device != nullptr && records.acked() == records.made() && device->admitted == records.made() &&
               device->view->actual() == run(i).local()->state();
    }

    /// The root's view of a truck is the card as its last visit left it.
    bool card_agreed(const Truck& truck) {
        const auto* device = run(Root).views()->device(truck.card.id());
        return device != nullptr && device->view->actual() == truck.slot.state;
    }
};

/// A scripted player: a truck carrying its colour from the first router of `path` to its last, over the links between,
/// and back empty. It leaves with a full truck, or toward the rocket with what its need and the duty en route take.
struct Route {
    Truck& truck;
    std::vector<char> path;
    std::size_t at = 0;
    bool out = false;
};

/// Creates the field's session and waits until every router plays it.
void load(Field& field) {
    field.act(Root, [&](tet::test::Node& n, std::uint64_t local) { n.create_session(field.setup, local); });
    // The register spreads hop by hop from the root's four neighbors.
    for (int waited = 0; waited < 60; ++waited) {
        field.pass(1000ms);
        bool loaded = true;
        for (std::size_t i = 1; i < Count; ++i)
            loaded = loaded && field.node(i).status() == tet::test::Node::Status::Loaded && field.node(i).partial();
        if (loaded)
            break;
    }

    for (std::size_t i = 1; i < Count; ++i)
        require(field.node(i).status() == tet::test::Node::Status::Loaded && field.node(i).partial(),
                "every router plays");
}

/**
 * A factory whose input and output are one colour: an empty truck of that colour skips the unload, whose guards then
 * hold no arm, and loads (ts/games/routing-game/README.md). F makes gray from no gray here, its input amount 0.
 */
void same_colour_in_and_out() {
    auto processes = round_processes();
    processes['F'] = {.inputs = {{Gray, 0}}, .output = {Gray, 1}};
    Field field(processes);
    load(field);
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
    field.pass(2000ms);

    for (int i = 0; i < 10; ++i)
        field.second();

    const auto f = router('F');
    auto& gray = *field.trucks[6];
    // F renders its input before its output, both gray: the output is the last.
    const auto output = [&] {
        const auto text = field.shown(f);
        return static_cast<std::uint32_t>(std::stoul(text.substr(text.rfind(" gray=") + 6)));
    };
    const auto stored = output();
    require(stored > 0 && gray.load() == 0, "F stores gray; the truck is empty");
    const auto tap = field.tap(f, gray);
    require(tap.arrival == "first" && tap.loaded && gray.load() == std::min(capacity, stored),
            "an empty truck loads where its colour goes in and comes out");
    const auto again = field.tap(f, gray);
    require(again.arrival == "stay" && again.unloaded && !again.loaded, "a laden one unloads into the input");
    std::cout << "routing game: an empty truck loads at a factory whose input and output are its colour\n";
}

/**
 * The round's time runs out before any Destination completes: the schedule's prepared pause stops every router at once,
 * the twelve out of the root's reach too, by its own clock; each shows the loss, and refuses a visit. While it runs,
 * each counts down to the pause. A round of 20 s here.
 */
void round_ends() {
    Field field(round_processes(), 20);
    load(field);
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
    field.pass(2000ms);

    for (int i = 0; i < 5; ++i)
        field.second();

    for (std::size_t i = 1; i < Count; ++i) {
        require(field.shown(i).find(" left=0:") != std::string::npos, "every router counts down to the round's end");
    }

    for (int i = 0; i < 16; ++i)
        field.second();

    for (std::size_t i = 1; i < Count; ++i) {
        const auto text = field.shown(i);
        require(text.starts_with("paused ") && field.lost(i), "every router shows the lost round");
    }

    auto& blue = *field.trucks[0];
    require(!field.visit(router('D'), blue) && blue.slot.events == 0, "after the round a router refuses a visit");

    for (std::size_t i = 0; i < Count; ++i)
        require(field.node(i).error() == std::nullopt, "nobody failed");

    std::cout << "routing game: a round whose time runs out unwon is lost, and refuses visits\n";
}

void play() {
    Field field;
    load(field);

    require(field.shown(router('E')) == "paused E sink brown=0/2 red=0/6 purple=0/8 idle done=0",
            "E is the sink, its three inputs empty against what a session needs");
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
    field.pass(2000ms);

    // A source starts on its first tick and finishes 8 s of game time later, not before: its `finish` is due then.
    const auto d = router('D');
    field.second();
    require(field.shown(d).find(" busy done=0") != std::string::npos, "D's source runs");

    for (int i = 0; i < 6; ++i)
        field.second();

    require(field.shown(d).find("done=0") != std::string::npos, "not done after 7 s");
    field.second();
    field.second();
    require(field.shown(d).find("done=1") != std::string::npos, "done after its 8 s");

    // A load takes as much as fits and the router gives exactly that: a first visit loads what D stores, and a later
    // one tops the part load up, to min(capacity, load + stored).
    auto& trucks = field.trucks;
    auto& blue = *trucks[15];
    const auto first_stock = field.stock(d, Blue);
    require(first_stock > 0 && first_stock < capacity, "D stores a part load");
    require(field.tap(d, blue).arrival == "first" && blue.load() == first_stock && field.stock(d, Blue) == 0,
            "a first visit loads what is stored");

    for (int i = 0; i < 9; ++i)
        field.second();

    const auto part = blue.load();
    const auto stored = field.stock(d, Blue);
    const auto runs = field.completed(d);
    const auto topped = field.tap(d, blue);
    require(stored > 0 && topped.arrival == "stay" && topped.loaded &&
                blue.load() == std::min(capacity, part + stored) &&
                (field.completed(d) != runs || field.stock(d, Blue) == stored - (blue.load() - part)),
            "a part load is topped up, the router giving exactly the gain");

    std::vector<Route> routes{
        {*trucks[0], {'D', 'B', 'F'}},       {*trucks[1], {'M', 'O', 'P'}},       {*trucks[2], {'B', 'A', 'C'}},
        {*trucks[3], {'O', 'K', 'L'}},       {*trucks[4], {'J', 'N'}},            {*trucks[5], {'G', 'C', 'A'}},
        {*trucks[6], {'F', 'N', 'J', 'I'}},  {*trucks[7], {'P', 'L', 'K'}},       {*trucks[8], {'C', 'K', 'I'}},
        {*trucks[9], {'L', 'D', 'H'}},       {*trucks[10], {'N', 'P', 'H'}},      {*trucks[11], {'A', 'I', 'K'}},
        {*trucks[12], {'I', 'M', 'E'}},      {*trucks[13], {'H', 'G', 'E'}},      {*trucks[14], {'K', 'O', 'M', 'E'}}};
    const std::map<Colour, std::uint32_t> rocket{{Brown, 2}, {Red, 6}, {Purple, 8}};
    const auto e = router('E');
    std::uint32_t duty = 0, delivered = 0;
    int seconds = 9;

    // Until the rocket is built, within the round's 900 s: each player taps once a second.
    for (; !field.won(e); ++seconds) {
        require(seconds < 900, "the rocket is built within the round");

        for (auto& route : routes) {
            auto& truck = route.truck;
            const auto here = router(route.path[route.at]);
            const auto hops = static_cast<std::uint32_t>(route.path.size() - 1);

            if (!route.out && route.at == 0) {
                // Toward the rocket only what it still needs, plus a unit of duty a hop.
                std::uint32_t batch = capacity;
                if (route.path.back() == 'E') {
                    const auto stored = field.stock(e, truck.colour);
                    const auto need = rocket.at(truck.colour) > stored ? rocket.at(truck.colour) - stored : 0;
                    batch = need ? std::min(capacity, need + hops) : capacity + 1;
                }

                if (truck.load() >= batch) {
                    route.out = true;
                    route.at = 1;
                } else if (batch <= capacity && field.stock(here, truck.colour) + truck.load() >= batch) {
                    const auto before = truck.load();
                    const auto stored = field.stock(here, truck.colour);
                    const auto done = field.completed(here);
                    const auto tap = field.tap(here, truck);
                    require(tap.loaded && truck.load() == std::min(capacity, before + stored),
                            "the truck loads as much as fits");
                    // A session that finished during the tap's visits added its output too.
                    require(field.completed(here) != done ||
                                field.stock(here, truck.colour) == stored - (truck.load() - before),
                            "the router gives what the truck loaded");
                }

                continue;
            }

            const auto before = truck.load();
            const auto last = route.out && route.at + 1 == route.path.size();
            const auto stored = last ? field.stock(here, truck.colour) : 0;
            const auto tap = field.tap(here, truck);
            require(tap.arrival == "hop", "every step is over a link");
            duty += before > 0;

            if (last) {
                // The sink's process may start on the next tick, not before: its storage still holds the load.
                const auto paid = before - (before > 0);
                require(tap.unloaded && truck.load() == 0, "the whole load is unloaded");
                require(field.stock(here, truck.colour) == stored + paid, "the router stores the load less the duty");
                delivered += paid;
                route.out = false;
            } else {
                require(truck.load() == before - (before > 0), "a hop pays one unit of duty");
            }

            route.at = route.out ? route.at + 1 : route.at - 1;
        }

        field.second();
    }

    std::cout << "routing game: rocket built after " << seconds << " s, " << delivered << " units delivered, " << duty
              << " paid as duty\n";
    require(field.shown(e).find(" left=") != std::string::npos, "the round goes on after the win, counting down");
    require(field.shown(e).find("done=1") != std::string::npos, "the rocket completed once");

    // Every router learns of the win from its neighbors, the twelve the root does not reach too.
    for (std::size_t i = 1; i < Count; ++i)
        require(field.won(i) || [&] {
            for (int wait = 0; wait < 30 && !field.won(i); ++wait)
                field.second();
            return field.won(i);
        }(), "every router shows the win");

    // The blue truck fills up at D; full, it changes nothing there.
    for (int i = 0; i < 30 && blue.load() < capacity; ++i) {
        field.second();
        field.tap(d, blue);
    }

    const auto full_stock = field.stock(d, Blue);
    const auto full_runs = field.completed(d);
    const auto full = field.tap(d, blue);
    require(blue.load() == capacity && full.arrival == "stay" && !full.loaded &&
                (field.completed(d) != full_runs || field.stock(d, Blue) == full_stock),
            "a full truck loads nothing and the router keeps its stock");

    // A tap again at the same router pays no duty, and a hop moves cargo less one unit. B makes green and takes
    // nothing: blue neither loads nor unloads there.
    const auto carried = blue.load();
    require(carried > 0 && field.tap(router('B'), blue).arrival == "hop" && blue.load() == carried - 1,
            "a hop over a link pays one unit of duty");
    require(field.tap(router('B'), blue).arrival == "stay" && blue.load() == carried - 1, "no duty for a re-tap");

    // B has no link to G: the truck crashes there, and stays crashed at every router.
    require(field.tap(router('G'), blue).arrival == "crash" && blue.slot.state[Intact] == 0, "a hop over no link crashes");
    for (const auto letter : {'B', 'D', 'G'}) {
        const auto tap = field.tap(router(letter), blue);
        require(tap.arrival.empty() && !tap.loaded && !tap.unloaded, "a crashed truck is refused everywhere");
    }

    // The root holds every router's records and its actual view is each router as played.
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.pause(local); });

    for (std::size_t i = 1; i < Count; ++i)
        require(field.settle_agreed(i), "the root's views are the router as played");

    for (const auto& truck : trucks)
        require(field.card_agreed(*truck), "the root's view of every card is the card");

    for (std::size_t i = 0; i < Count; ++i)
        require(field.node(i).error() == std::nullopt, "nobody failed");
}

/// The class loads with its `rg_box` device adapter, the largest, within a session's arena, a router with the truck it hosts
/// (docs/architecture.md).
void arena(const char* name, const char* guest = nullptr) {
    const auto index = tet::decode_package_index(package);
    const tet::PackageCode code = [&](tet::PackageIndex::Range range) {
        return std::string(reinterpret_cast<const char*>(package.data()) + range.offset, range.size);
    };
    const auto load = [&](const char* type, const std::shared_ptr<bayou::JsEngine>& engine) {
        const auto at = *index.find_class(type);
        return bayou::load_class<bayou::SessionGame>(index, code, at, index.adapter_range(at, "rg_box"), engine);
    };
    std::size_t needed = 0;

    for (std::size_t arena = 8192; !needed && arena <= bayou::SessionGame::arena_bytes; arena += 256) {
        try {
            const auto engine = std::make_shared<bayou::JsEngine>(arena);
            const auto hosted = guest ? load(guest, engine) : nullptr;
            load(name, engine);
            needed = arena;
        } catch (const std::exception&) {
        }
    }

    require(needed != 0, "the class loads in its arena");
    std::cout << "routing game: the " << name << (guest ? " with its guest " : "") << (guest ? guest : "") << " loads in "
              << needed << " B of its " << bayou::SessionGame::arena_bytes << " B arena\n";
}

/// The recorded inputs nothing else reads, for a rule run outside a device.
struct NoEffects final : tet::bayou::Effects {
    void request(std::uint32_t, std::span<const std::uint8_t>) override {}
    void push_timeline_event(std::uint32_t, std::span<const std::uint8_t>) override {}
    void read(std::uint32_t, std::uint32_t, std::uint32_t) override {}
};

/**
 * The duration is a rule: `start` schedules `finish` at its recorded game time plus the setup's duration, and
 * `finish`'s guard compares its own recorded game time with that, so replay refuses a `finish` recorded a millisecond
 * early, whatever a device adapter did.
 */
void duration() {
    const auto index = tet::decode_package_index(package);
    const tet::PackageCode code = [&](tet::PackageIndex::Range range) {
        return std::string(reinterpret_cast<const char*>(package.data()) + range.offset, range.size);
    };
    const auto at = *index.find_class("source");
    const auto game = bayou::load_class<bayou::SessionGame>(index, code, at, index.adapter_range(at, "generic"),
                                                            bayou::SessionGame::arena_bytes);
    std::vector<bayou::SetupEntry> row;

    // D, a source of blue.
    for (const auto& [name, value] : {std::pair{"letter", 3u},
                                      {"router", 3u},
                                      {"links", link_mask('D')},
                                      {"duration", 8000u},
                                      {"out", 2u},
                                      {"outAmount", 1u},
                                      {"capacity", 20u},
                                      {"duty", 1u},
                                      {"round", 900u}}) {
        const auto key = std::ranges::find(index.keys, std::string_view(name), [](const auto& k) { return k.name; });
        require(key != index.keys.end(), "a routing game setup key");
        row.push_back({.key = key->key, .value = value});
    }

    auto state = game->initial({.mac = {}, .session_seed = 0, .row = row});
    const tet::partial::Replay::Recorded reads;
    NoEffects effects;
    std::array<std::uint8_t, bayou::SessionGame::max_record_bytes> buffer{};
    const auto start = game->input("tick", state, {.now = 0, .game = 5000}, reads, buffer);
    require(start && game->execute(state, *start, {}, reads, effects) == bayou::SessionGame::Outcome::Applied,
            "a source starts at 5 s");
    require(!game->due(state, 12'999) && game->due(state, 13'000), "its finish is due at 13 s, not before");

    std::array<std::uint8_t, bayou::SessionGame::max_record_bytes> early{};
    const auto finish = game->scheduled(game->due(state, 13'000)->code, state, 13'000, reads, early);
    require(finish && finish->values.size() >= 4, "a finish records its game time");
    const auto judged = [&](std::uint32_t time) {
        // The recorded game time is the first word of a record without inputs (docs/rules.md).
        std::ranges::copy(std::array{static_cast<std::uint8_t>(time), static_cast<std::uint8_t>(time >> 8),
                                     static_cast<std::uint8_t>(time >> 16), static_cast<std::uint8_t>(time >> 24)},
                          early.begin());
        auto copy = state;
        return game->execute(copy, *finish, {}, reads, effects, bayou::SessionGame::Phases::Guard);
    };
    require(judged(12'999) == bayou::SessionGame::Outcome::Refused, "a finish recorded before the duration is refused");
    require(judged(13'000) == bayou::SessionGame::Outcome::Applied, "and one recorded at it applies");
    std::cout << "routing game: a process finishes no earlier than its duration\n";
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: routing_game_schwi_tests <bayou-js-dir>");
    package = read_package(argv[1], "routing");
    arena("truck");
    for (const auto* name : {"source", "factory", "sink"}) {
        arena(name);
        arena(name, "truck");
    }
    duration();
    same_colour_in_and_out();
    play();
    round_ends();
    std::cout << "the routing game over Schwi passed\n";
}
