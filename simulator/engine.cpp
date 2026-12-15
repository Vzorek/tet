#include "engine.hpp"

#include "bricks/tet/node.hpp"
#include "bricks/schwi/visualization.hpp"
#include "support/fake_card.hpp"
#include "support/recording_hardware.hpp"
#include "../computer/root_console.hpp"
#include "bricks/tet/device_identifier.hpp"
#include "bricks/tet/journal_sizes.hpp"
#include "support/schwi_common.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <functional>
#include <iomanip>
#include <map>
#include <optional>
#include <sstream>
#include <stdexcept>

namespace bricks::tet::simulator {
namespace {
using namespace std::chrono_literals;
using Node = tet::test::Node;
using schwi::detail::append_json_string;
using tet::test::MeshNetwork;

std::string quote(const std::string& text) {
    std::string out;
    append_json_string(out, text);
    return out;
}

std::string mac_string(std::uint64_t value) {
    std::ostringstream out;
    out << std::hex << std::setfill('0');
    for (int i = 5; i >= 0; --i) {
        if (i != 5)
            out << ':';

        out << std::setw(2) << ((value >> (8 * i)) & 255);
    }

    return out.str();
}

const char* status_name(Node::Status status) {
    switch (status) {
    case Node::Status::Idle:
        return "Idle";
    case Node::Status::Waiting:
        return "Waiting";
    case Node::Status::Unassigned:
        return "Unassigned";
    case Node::Status::Invalid:
        return "Invalid";
    case Node::Status::Failed:
        return "Failed";
    case Node::Status::Loaded:
        return "Loaded";
    }

    return "Unknown";
}

void coordinate(double value) {
    if (!std::isfinite(value) || std::abs(value) > 1'000'000)
        throw std::invalid_argument("positions must be finite and within +/-1000000");
}

struct Act {
    std::function<void(schwi::Context&)> run;
};

/// Signal strength as a radio reports it: whole dBm.
std::optional<std::int8_t> dbm(double rssi) {
    if (std::isnan(rssi))
        return std::nullopt;

    return static_cast<std::int8_t>(std::clamp(std::lround(rssi), -128l, 127l));
}

struct Resident {
    /// What is lost when the device is switched off; its flash stays.
    struct Powered {
        std::unique_ptr<MeshNetwork> network;
        std::unique_ptr<Node> node;
    };

    DeviceConfig config;
    std::size_t index;
    std::optional<schwi::MovementHandle> movement;
    std::function<void(std::size_t)> on_objective_reached;
    std::uint64_t now = 0;
    std::uint64_t booted = 0;
    /// As on its board: the root's journal for the root, else the device's own (`journal_sizes`, docs/storage.md).
    esp_partition_t journal;
    bricks::tet::MemoryFileStore library_files{64 * 4096};
    std::mt19937_64 random;
    std::unique_ptr<Powered> powered;
    std::function<std::uint64_t(std::size_t)> mac_of; ///< A device's MAC by its index.
    std::optional<schwi::Context> context;            ///< Of the event being handled.
    std::size_t frames = 0;
    // What the firmware's loop watches to read the card on the reader once more (`Node::started_session`, `revisits`).
    std::uint32_t started_session = 0;
    std::uint32_t revisits = 0;
    /// Parts of trades given up by its boots before this one, by `TransactionMode` (`LocalPlay::given_up`).
    std::array<std::uint64_t, 2> given_up{};

    /// `required` is the root the game requires, for the size of the root's journal.
    Resident(DeviceConfig device, std::size_t index, std::uint32_t seed, RootType required)
        : config(std::move(device)), index(index),
          journal(journal_sizes::journal_bytes(config.device_type, index == 0, required)),
          random((std::uint64_t{seed} << 32) + index) {}

    Node* node() const {
        return powered ? powered->node.get() : nullptr;
    }

    /// The device's own clock.
    std::uint64_t local() const {
        return now - booted;
    }

    /// `mac_of` gives a device's MAC by its index.
    void switch_on(std::function<std::uint64_t(std::size_t)> macs) {
        mac_of = std::move(macs);
        booted = now;
        powered.reset(
            new Powered{.network = std::make_unique<MeshNetwork>(config.mac, [this] { return local(); }), .node = {}});
        powered->node = std::make_unique<Node>(
            Node::Storage{.journal = &journal, .library = &library_files}, config.mac,
            config.device_type, config.class_name, MeshNetwork::payload_bytes, index == 0, [this] { return random(); },
            RootType::Full);
        auto& node = *powered->node;
        // Its board's render API, as the device binds it: an adapter's memory is what it is on the device.
        node.hardware()._device_type = config.device_type;
        started_session = revisits = 0;

        if (!config.identifier.empty())
            node.set_identifier(config.identifier);

        node.send = [this](const bricks::disnet::mesh::SendOptions& options, std::span<const std::uint8_t> payload) {
            ++frames;
            return powered->network->send(options, payload);
        };
        node.writable = [this](std::uint8_t priority) { return powered->network->writable(priority); };
        node.air = [this] { return powered->network->air_heard(); };

        if (context)
            powered->network->bind(*context);

        powered->network->receive = [this](const bricks::disnet::mesh::Received& message) {
            powered->node->receive(message);
        };
    }

    void switch_off() {
        for (const auto mode : {bayou::TransactionMode::AssumeFailed, bayou::TransactionMode::AssumeSucceeded})
            given_up[static_cast<std::size_t>(mode)] += given_up_now(mode);

        powered.reset();
    }

    /// Parts of trades given up since it booted, by `mode`.
    std::uint64_t given_up_now(bayou::TransactionMode mode) const {
        const auto* partial = powered ? powered->node->partial() : nullptr;
        const auto* local = partial ? partial->local() : nullptr;
        return local ? local->given_up(mode) : 0;
    }

    void bind(schwi::Context& context) {
        now = std::chrono::duration_cast<std::chrono::milliseconds>(context.now().time_since_epoch()).count();
        this->context.emplace(context);

        if (powered)
            powered->network->bind(context);
    }
};

/// A state's fields and own LVar components as JSON: `[[code,value],...]`, in `Game::value` order.
std::string fields_json(const bayou::SessionGame& game, const bayou::SessionGame::State& state) {
    std::string out = "[";

    for (std::size_t i = 0; i < game.field_count() + game.component_count(); ++i) {
        const auto code = i < game.field_count() ? game.field(i).code : game.component(i - game.field_count()).code;
        out += (i ? ",[" : "[") + std::to_string(code) + "," + std::to_string(game.value(state, i)) + "]";
    }

    return out + "]";
}

struct State {
    std::unique_ptr<Resident> resident;
};

/// How often each rule and arm applied, by class code and handler code (`bayou::applied_probe`): of the one engine alive.
std::map<std::pair<std::uint32_t, std::uint32_t>, std::uint64_t> applied;

/// A card and where it lies: an NTAG in memory, which keeps what visits wrote on it.
struct Card {
    CardConfig config;
    tet::test::FakeCard tag;
    std::optional<std::size_t> host; ///< The device whose reader it lies on.
    std::string input;               ///< What it was held there for, for a visit once more.
    std::string fields = "[]";       ///< Its values as its last committed visit left them, as `fields_json` gives them.
    std::string class_index = "null";

    Card(CardConfig card, std::uint16_t serial) : config(std::move(card)), tag(serial, config.pages) {
        tag._present = false;
    }
};

const char* outcome_name(bayou::Host::Visit::Outcome outcome) {
    using Outcome = bayou::Host::Visit::Outcome;

    switch (outcome) {
    case Outcome::Committed:
        return "Committed";
    case Outcome::NoEvent:
        return "NoEvent";
    case Outcome::NotCommitted:
        return "NotCommitted";
    case Outcome::Ambiguous:
        return "Ambiguous";
    case Outcome::Rejected:
        return "Rejected";
    case Outcome::NotHosted:
        return "NotHosted";
    }

    return "NotHosted";
}

schwi::Config radio_config(const Scenario& scenario) {
    if (!std::isfinite(scenario.range) || scenario.range <= 0 || scenario.range > 1'000'000)
        throw std::invalid_argument("range must be in (0,1000000]");

    if (scenario.near != 0 && !(scenario.touch > 0 && scenario.touch < scenario.near && scenario.near < 1'000'000))
        throw std::invalid_argument("near must be more than touch, and touch more than 0");

    if (scenario.delivery_delay_ms > 1000)
        throw std::invalid_argument("deliveryDelayMs must be at most 1000");

    // -90 dBm where reach ends, so that a game's `near` (-70 dBm) is two thirds of it.
    auto rssi = [range = scenario.range](double distance) { return -30.0 - 60.0 * distance / range; };

    // Tet's thresholds at the given distances, and beyond them never out of reach.
    const auto placed = [touch = scenario.touch, near = scenario.near](double distance) {
        return distance <= touch  ? std::lerp(-30.0, -50.0, distance / touch)
               : distance <= near ? std::lerp(-50.0, -70.0, (distance - touch) / (near - touch))
                                  : std::lerp(-70.0, -85.0, std::min(1.0, (distance - near) / near));
    };

    return {.radio = {.rssi_from_distance = scenario.near > 0 ? std::function<double(double)>(placed) : rssi,
                      .reachability_threshold = -90.0,
                      .delivery_delay = std::chrono::milliseconds{scenario.delivery_delay_ms}},
            .seed = scenario.seed,
            .record = scenario.trace ? schwi::Config::Record::Ram : schwi::Config::Record::Off};
}
} // namespace

struct Engine::Impl {
    using TypeHandle = decltype(std::declval<schwi::Simulation&>().add_device_class(
        std::declval<std::function<State()>>(),
        schwi::on<Act>(std::declval<std::function<void(schwi::Context&, State&, const Act&)>>()),
        schwi::on<schwi::PacketReceived>(
            std::declval<std::function<void(schwi::Context&, State&, const schwi::PacketReceived&)>>()),
        schwi::on<schwi::ObjectiveReached>(
            std::declval<std::function<void(schwi::Context&, State&, const schwi::ObjectiveReached&)>>())));

    static constexpr std::size_t max_devices = 64;
    /// As many as a setup has card rows.
    static constexpr std::size_t max_cards = 32;
    /// The longest a game is simulated: a day.
    static constexpr std::uint64_t max_ms = 24 * 3600 * 1000;

    std::vector<std::uint8_t> package;
    Scenario scenario;
    PackageIndex index;
    schwi::Simulation sim;
    std::vector<schwi::TypedDeviceHandle<State>> devices;
    std::vector<std::uint64_t> macs;
    std::vector<std::unique_ptr<Card>> cards;
    tet::computer::RootConsole<tet::test::Node> console{[this](auto run) { act(0, std::move(run)); }};
    std::uint16_t setup = 1;
    std::uint64_t now = 0;
    std::uint64_t next_poll = 0;
    std::unique_ptr<Resident> added; ///< The device being added, for the type's factory.
    TypeHandle type;

    Impl(std::vector<std::uint8_t> bytes, Scenario config)
        : package(std::move(bytes)), scenario(std::move(config)), index(decode_package_index(package)),
          sim(radio_config(scenario)), type(device_type()) {
        if (scenario.devices.empty() || scenario.devices.size() > max_devices)
            throw std::invalid_argument("a scenario needs 1 to 64 devices");

        if (scenario.poll_ms < 10 || scenario.poll_ms > 1000)
            throw std::invalid_argument("pollMs must be between 10 and 1000");

        next_poll = scenario.poll_ms;

        if (scenario.tick_ms && (scenario.tick_ms < scenario.poll_ms || scenario.tick_ms > 3'600'000))
            throw std::invalid_argument("tickMs must be between pollMs and an hour");

        for (const auto& device : scenario.devices)
            add_device(device);

        for (const auto& card : scenario.cards)
            add_card(card);

        if (scenario.session)
            create_session();

        applied.clear();
        bayou::applied_probe = [](std::uint32_t class_id, std::uint32_t handler) { ++applied[{class_id, handler}]; };
        schedule_poll();
        tick();
    }

    ~Impl() {
        bayou::applied_probe = nullptr;

        // Close full-root history files before removing their private transient directory.
        for (std::size_t i = 0; i < devices.size(); ++i)
            resident(i).switch_off();
    }

    TypeHandle device_type() {
        return sim.add_device_class(
            std::function<State()>([this] { return State{std::move(added)}; }),
            schwi::on<Act>(std::function<void(schwi::Context&, State&, const Act&)>(
                [](schwi::Context& ctx, State& state, const Act& act) {
                    state.resident->bind(ctx);
                    act.run(ctx);
                })),
            schwi::on<schwi::PacketReceived>(
                std::function<void(schwi::Context&, State&, const schwi::PacketReceived&)>(
                    [](schwi::Context& ctx, State& state, const schwi::PacketReceived& packet) {
                        state.resident->bind(ctx);

                        if (state.resident->powered)
                            state.resident->powered->network->heard(state.resident->mac_of(packet.source.value),
                                                                    packet.payload, dbm(packet.rssi));
                    })),
            schwi::on<schwi::ObjectiveReached>(
                std::function<void(schwi::Context&, State&, const schwi::ObjectiveReached&)>(
                    [](schwi::Context&, State& state, const schwi::ObjectiveReached& reached) {
                        if (const auto& called = state.resident->on_objective_reached)
                            called(reached.objective);
                    })));
    }

    std::size_t add_device(DeviceConfig device) {
        const auto i = devices.size();
        coordinate(device.x);
        coordinate(device.y);

        if (i == max_devices)
            throw std::invalid_argument("a scenario needs 1 to 64 devices");

        if (!device.mac)
            device.mac = 0x020000000000ULL + i;

        if (device.mac > 0xffffffffffffULL || std::ranges::find(macs, device.mac) != macs.end())
            throw std::invalid_argument("device MACs must be unique 48-bit values");

        if (device.name.empty())
            device.name = i == 0 ? "Root" : "Device " + std::to_string(i);

        if (!device.identifier.empty() && !valid_device_identifier(device.identifier))
            throw std::invalid_argument("an identifier is 1 to 12 ASCII letters, digits, '-' or '_'");

        added = std::make_unique<Resident>(device, i, scenario.seed, index.required_root);
        macs.push_back(device.mac);
        devices.push_back(sim.add_device(type));
        sim.set_position(devices.back(), {.x = device.x, .y = device.y});
        auto& resident = this->resident(i);
        resident.now = now;

        if (!device.device) {
            if (!device.class_name.empty() || !device.values.empty() || !device.identifier.empty())
                throw std::invalid_argument(device.name + " carries no device, so it has no class, values or identifier");

            return i;
        }

        // Every device has the game from the start: its transfer over the radio is not simulated.
        resident.switch_on([this](std::size_t from) { return macs.at(from); });
        resident.node()->library().put(package);

        if (!device.on)
            resident.switch_off();

        return i;
    }

    void add_card(CardConfig card) {
        const auto i = cards.size();

        if (i == max_cards)
            throw std::invalid_argument("a scenario has at most 32 cards");

        if (card.name.empty())
            card.name = "Card " + std::to_string(i + 1);

        if (std::ranges::any_of(cards, [&](const auto& other) { return other->config.name == card.name; }))
            throw std::invalid_argument("two cards are called " + card.name);

        if (std::ranges::find(bayou::device_limits::card_model_pages, card.pages) ==
            bayou::device_limits::card_model_pages.end())
            throw std::invalid_argument("a card is an NTAG213, NTAG215 or NTAG216");

        if (card.class_name.empty() && !card.values.empty())
            throw std::invalid_argument(card.name + " has values, so it needs a className");

        if (card.carrier && *card.carrier >= devices.size())
            throw std::invalid_argument(card.name + " is carried by a device that is not there");

        cards.push_back(std::make_unique<Card>(std::move(card), static_cast<std::uint16_t>(i + 1)));
        auto& added = *cards.back();

        if (added.config.colour || added.config.marking) {
            added.tag._present = true;
            bayou::CardStore::write_label(added.tag, {.colour = added.config.colour, .marking = added.config.marking});
            added.tag._present = false;
        }
    }

    Card& card(std::size_t i) {
        if (i >= cards.size())
            throw std::out_of_range("there is no such card");

        return *cards[i];
    }

    /// The setup row of card `card`, if it has a class: by the colour and marking on it, else by its id.
    std::optional<Setup::Row> card_row(const Card& card) const {
        using Row = Setup::Row;

        if (card.config.class_name.empty())
            return std::nullopt;

        Row row{.class_name = card.config.class_name};

        if (card.config.colour || card.config.marking) {
            row.match = (card.config.colour ? Row::colour_match : 0) | (card.config.marking ? Row::marking_match : 0);
            row.colour = card.config.colour;
            row.marking = card.config.marking;
        } else {
            row.match = Row::uid_match;
            row.id = card.tag.id();
        }

        for (const auto& [name, number] : card.config.values)
            row.values.push_back(value(name, number));

        return row;
    }

    /// Whether device `i` has a card reader: its class hosts a guest class.
    bool reader(std::size_t i) const {
        const auto& device = resident(i);
        std::optional<std::size_t> played;

        if (const auto* node = device.node(); node && node->partial() && node->partial()->game())
            played = node->partial()->class_index();
        else if (const auto found = std::ranges::find(index.classes, device.config.class_name, [](const auto& type) {
                     return type.name;
                 });
                 found != index.classes.end())
            played = static_cast<std::size_t>(found - index.classes.begin());

        return played && *played < 32 && std::ranges::any_of(index.classes, [&](const auto& type) {
                   return type.guest && ((type.guest->hosts >> *played) & 1);
               });
    }

    /// One visit of `held` to the device it lies on, as its firmware makes one: the visit, then a poll that settles it.
    Presented visit(Card& held, Node& node, std::uint64_t local) {
        bayou::Host::Visit result;
        result = node.visit(held.tag, held.input, local);
        node.poll(local);

        if (result.outcome == bayou::Host::Visit::Outcome::Committed && result.game) {
            held.fields = fields_json(*result.game, result.slot.state);
            held.class_index = std::to_string(result.class_id - 1);
        }

        return {.outcome = outcome_name(result.outcome),
                .applied = result.event_applied,
                .refused = std::string(result.refused())};
    }

    /**
     * As the firmware's loop does after a poll: a session's first start, or provisioning, initializes cards, and the
     * organizer's new values for the card on the reader are written, so the card that lies there is visited once more.
     */
    void again(std::size_t i, Node& node, std::uint64_t local) {
        auto& device = resident(i);
        const auto session = node.started_session(), count = node.revisits();

        if (session == device.started_session && count == device.revisits)
            return;

        device.started_session = session;
        device.revisits = count;

        for (auto& held : cards)
            if (held->host == i)
                visit(*held, node, local);
    }

    /// Card `i` leaves the reader it lies on.
    void take_away(std::size_t i) {
        auto& held = card(i);

        if (!held.host)
            return;

        if (auto* node = resident(*held.host).node())
            node->hardware()._guest.reset();

        held.host.reset();
        held.tag._present = false;
    }

    Setup::Value value(const std::string& name, std::uint32_t value) const {
        const auto key = std::ranges::find(index.keys, name, [](const auto& key) { return key.name; });

        if (key == index.keys.end())
            throw std::invalid_argument("unknown setup key: " + name);

        return {.key = key->key, .value = value};
    }

    void create_session() {
        Setup plan{.number = setup, .name = "Browser simulation", .game = index.name};

        for (const auto& [name, number] : scenario.values)
            plan.info.push_back(value(name, number));

        // A list of names for setup.names: the scenario's, else the fewest it takes, numbered.
        for (const auto& key : index.keys) {
            if (key.kind != PackageIndex::KeyKind::Names)
                continue;

            auto& list = plan.names.emplace_back(Setup::Names{.key = key.key});
            const auto given = std::ranges::find(scenario.names, key.name, [](const auto& item) { return item.first; });

            if (given != scenario.names.end())
                list.names = given->second;

            for (std::uint32_t name = 1; given == scenario.names.end() && name <= key.min; ++name)
                list.names.push_back(std::to_string(name));
        }

        // A device declares its class itself (`DeviceConfig::class_name`, given to its node); its row holds its values.
        // One with a persistent name has its row by that name, whose values may come from it (`setup.fromIdentifier`).
        for (std::size_t i = 0; i < devices.size(); ++i) {
            const auto& device = resident(i).config;
            Setup::Row entry{.match = Setup::Row::mac_match, .id = device.mac};

            if (!device.device)
                continue;

            if (!device.identifier.empty())
                entry = {.match = Setup::Row::name_match, .name = device.identifier};

            for (const auto& [name, number] : device.values)
                entry.values.push_back(value(name, number));

            if (!entry.values.empty() || !device.identifier.empty())
                plan.rows.push_back(std::move(entry));
        }

        // Then the cards' rows, in their order, which a host tries them in.
        for (const auto& card : cards)
            if (auto row = card_row(*card))
                plan.rows.push_back(std::move(*row));

        node(0).library().put(encode(plan));
        act(0, [&](Node& root, std::uint64_t local) { root.create_session(setup, local); });
        tick();
    }

    Resident& resident(std::size_t i) {
        if (i >= devices.size())
            throw std::out_of_range("device index is outside the roster");

        return *sim.state(devices[i]).resident;
    }

    const Resident& resident(std::size_t i) const {
        return const_cast<Impl*>(this)->resident(i);
    }

    Node& node(std::size_t i) {
        auto* node = resident(i).node();

        if (!node)
            throw std::runtime_error(resident(i).config.name +
                                     (resident(i).config.device ? " is switched off" : " carries no device"));

        return *node;
    }

    void act(std::size_t i, std::function<void(Node&, std::uint64_t local)> run) {
        node(i);
        sim.at(std::chrono::milliseconds{now}, devices[i],
               Act{[this, i, run = std::move(run)](auto&) { run(node(i), resident(i).local()); }});
        sim.run_until(schwi::Simulation::TimePoint{std::chrono::milliseconds{now}});
    }

    void schedule_poll() {
        // The hardware's `tick`, at each multiple of `tick_ms`.
        const auto tick = scenario.tick_ms && next_poll / scenario.tick_ms != (next_poll - scenario.poll_ms) / scenario.tick_ms;

        // Queue one group ahead, so external advanceTo chunk sizes cannot change trace IDs.
        for (std::size_t i = 0; i < devices.size(); ++i)
            sim.at(std::chrono::milliseconds{next_poll}, devices[i], Act{[this, i, tick](auto&) {
                       auto& device = resident(i);

                       if (auto* node = device.node()) {
                           node->poll(device.local());
                           again(i, *node, device.local());

                           if (tick)
                               node->input("tick", device.local());
                       }
                   }});
    }

    /// Each device's render tick. A tick without any change is what hardware does most, and costs little.
    void tick() {
        for (std::size_t i = 0; i < devices.size(); ++i) {
            auto& device = resident(i);
            device.now = now;

            if (auto* node = device.node())
                node->tick(device.local());
        }
    }
};

Engine::Engine(std::vector<std::uint8_t> package, Scenario scenario)
    : m_impl(std::make_unique<Impl>(std::move(package), std::move(scenario))) {}
Engine::~Engine() = default;

void Engine::advance_to(double ms) {
    auto& engine = *m_impl;
    if (!std::isfinite(ms) || ms < engine.now || ms > Impl::max_ms || std::floor(ms) != ms)
        throw std::invalid_argument("advanceTo needs integer milliseconds between the current time and a day");
    const auto target = static_cast<std::uint64_t>(ms);
    while (engine.next_poll <= target) {
        engine.now = engine.next_poll;
        engine.sim.run_until(schwi::Simulation::TimePoint{std::chrono::milliseconds{engine.now}});
        engine.next_poll += engine.scenario.poll_ms;
        engine.schedule_poll();
        engine.tick();
    }

    engine.sim.run_until(schwi::Simulation::TimePoint{std::chrono::milliseconds{target}});
    engine.now = target;
}

void Engine::power(std::size_t device, bool on) {
    auto& engine = *m_impl;
    auto& resident = engine.resident(device);

    if (on == static_cast<bool>(resident.powered) || !resident.config.device)
        return;

    resident.now = engine.now;

    if (on) {
        resident.switch_on([&engine](std::size_t from) { return engine.macs.at(from); });
    } else {
        for (std::size_t card = 0; card < engine.cards.size(); ++card)
            if (engine.cards[card]->host == device)
                engine.take_away(card);

        resident.switch_off();

        if (resident.movement)
            resident.movement->pause();
    }
}

bool Engine::dispatch(std::size_t device, const std::string& input) {
    if (input.empty() || input.size() > 256)
        throw std::invalid_argument("input names need 1 to 256 bytes");

    bool accepted = false;
    m_impl->act(device, [&](Node& node, std::uint64_t local) { accepted = node.input(input, local); });
    m_impl->tick();
    return accepted;
}

void Engine::reading(std::size_t device, const std::string& name, std::int32_t value) {
    m_impl->node(device).hardware().set(name, value);
}

void Engine::move(std::size_t device, double x, double y) {
    coordinate(x);
    coordinate(y);
    m_impl->sim.set_position(m_impl->devices[device], {.x = x, .y = y});
}

void Engine::start_objective_movement(std::size_t device, schwi::ObjectiveMovement movement,
                                      std::function<void(std::size_t objective)> on_objective_reached) {
    auto& engine = *m_impl;
    auto& resident = engine.resident(device);

    if (resident.movement)
        resident.movement->stop();

    resident.on_objective_reached = std::move(on_objective_reached);
    resident.movement = schwi::start_objective_movement(engine.sim, engine.devices[device], std::move(movement),
                                                        std::chrono::milliseconds{Impl::max_ms - engine.now + 1});
}

void Engine::take_over(std::size_t device, bool taken) {
    if (auto& movement = m_impl->resident(device).movement)
        taken ? movement->pause() : movement->resume();
}

Presented Engine::present(std::size_t card, std::size_t device, const std::string& input) {
    auto& engine = *m_impl;
    auto& held = engine.card(card);
    engine.node(device);

    if (input.size() > 256)
        throw std::invalid_argument("input names need at most 256 bytes");

    if (!engine.reader(device))
        throw std::invalid_argument(engine.resident(device).config.name + " has no card reader");

    if (held.host != device)
        withdraw(card);

    for (std::size_t other = 0; other < engine.cards.size(); ++other)
        if (other != card && engine.cards[other]->host == device)
            withdraw(other);

    held.host = device;
    held.input = input;
    held.tag.present();
    engine.node(device).hardware()._guest = GuestType::Card;
    Presented out;
    engine.act(device, [&](Node& node, std::uint64_t local) { out = engine.visit(held, node, local); });
    engine.tick();
    return out;
}

void Engine::withdraw(std::size_t card) {
    m_impl->take_away(card);
    m_impl->tick();
}

std::size_t Engine::command(const std::string& line) {
    tet::Words in(line);
    std::string name;
    in >> name;

    if (name != "create" && name != "start" && name != "pause" && name != "cancel" && name != "next" && name != "end")
        throw std::invalid_argument("command must be create, start, pause, cancel, next or end");

    std::size_t out = 0;
    m_impl->act(0, [&](Node& root, std::uint64_t local) {
        if (name == "create")
            root.create_session(m_impl->setup, local);
        else if (name == "cancel")
            session_console::cancel(root, in, local);
        else if (name == "end")
            out = session_console::end(root, in, local);
        else if (name == "next")
            out = root.expedite(local);
        else
            out = session_console::boundary(root, name == "start", in, local);
    });
    m_impl->tick();
    return out;
}

std::string Engine::console(const std::string& line) {
    return m_impl->console.answer(m_impl->node(0), m_impl->macs[0], m_impl->resident(0).local(), line);
}

std::string Engine::read_frame() const {
    const auto& engine = *m_impl;
    std::ostringstream out;
    out << "{\"timeMs\":" << engine.now << ",\"range\":" << engine.scenario.range
        << ",\"timelineCapacity\":" << Timeline::capacity << ",\"devices\":[";
    for (std::size_t i = 0; i < engine.devices.size(); ++i) {
        if (i)
            out << ',';

        const auto& resident = engine.resident(i);
        const auto at = engine.sim.position(engine.devices[i]);
        out << "{\"index\":" << i << ",\"mac\":" << quote(mac_string(resident.config.mac))
            << ",\"name\":" << quote(resident.config.name) << ",\"className\":" << quote(resident.config.class_name)
            << ",\"deviceType\":" << quote(resident.config.device_type) << ",\"x\":" << at.x << ",\"y\":" << at.y
            << ",\"on\":" << (resident.powered || !resident.config.device ? "true" : "false")
            << ",\"device\":" << (resident.config.device ? "true" : "false") << ",\"reader\":" << (engine.reader(i) ? "true" : "false");

        if (resident.movement) {
            const auto& status = resident.movement->status();
            out << ",\"objective\":" << status.objective << ",\"travelling\":" << (status.travelling ? "true" : "false")
                << ",\"taken\":" << (status.paused ? "true" : "false");
        }

        auto* const powered = resident.node();

        if (!powered) {
            out << ",\"status\":" << (resident.config.device ? "\"Off\"" : "\"None\"") << ",\"problem\":\"\",\"active\":false,\"provisioning\":false,\"error\":null,\"shown\":null,\"told\":null,\"renderWarnings\":[],\"lit\":{},\"renders\":0,"
                   "\"inputsAccepted\":0,\"framesSent\":"
                << resident.frames << ",\"journalWritten\":" << resident.journal.bytes_written
                << ",\"journalBytes\":" << resident.journal.size << ",\"givenUp\":["
                << resident.given_up[0] << ',' << resident.given_up[1]
                << "],\"state\":[],\"fields\":[],\"classIndex\":null}";
            continue;
        }

        auto& node = *powered;
        const auto& hardware = node.hardware();
        out << ",\"status\":" << quote(status_name(node.status())) << ",\"problem\":" << quote(node.problem())
            << ",\"active\":" << (node.device().active() ? "true" : "false")
            << ",\"provisioning\":" << (node.provisioning() ? "true" : "false")
            << ",\"error\":" << (node.error() ? quote(std::string(tet::name(*node.error()))) : "null")
            << ",\"shown\":" << (hardware._shown ? quote(*hardware._shown) : "null")
            << ",\"told\":" << (hardware._told.empty() ? "null" : quote(hardware._told.back()))
            << ",\"renderWarnings\":[";

        for (std::size_t warning = 0; warning < hardware._render_warnings.size(); ++warning)
            out << (warning ? "," : "") << quote(hardware._render_warnings[warning]);

        // What its lights show, as "#rrggbb" by group: what a player near it sees.
        out << "],\"lit\":{";

        for (bool first = true; const auto& [group, lights] : hardware._lit) {
            out << (first ? "" : ",") << quote(group) << ":[";
            first = false;

            for (std::size_t i = 0; i < lights.size(); ++i) {
                char colour[8];
                std::snprintf(colour, sizeof colour, "#%06x", static_cast<unsigned>(lights[i]));
                out << (i ? "," : "") << '"' << colour << '"';
            }

            out << ']';
        }

        out << "}"
            << ",\"renders\":" << node._renders << ",\"inputsAccepted\":" << node._events
            << ",\"framesSent\":" << resident.frames << ",\"journalWritten\":" << resident.journal.bytes_written
                << ",\"journalBytes\":" << resident.journal.size
            << ",\"givenUp\":["
            << resident.given_up[0] + resident.given_up_now(bayou::TransactionMode::AssumeFailed) << ','
            << resident.given_up[1] + resident.given_up_now(bayou::TransactionMode::AssumeSucceeded)
            << "],\"timelineBytes\":" << node.device().state().timeline.bytes();
        const bayou::SessionGame::State* state = nullptr;
        std::string fields = "[]", class_index = "null";
        if (const auto* partial = node.partial()) {
            if (const auto* root = partial->root()) {
                state = &root->state();
                out << ",\"timelineEvents\":" << root->timeline_events() << ",\"violations\":[";

                for (bool first = true; const auto& violation : partial->violations()) {
                    out << (first ? "" : ",") << "{\"name\":" << quote(violation.name)
                        << ",\"threw\":" << (violation.threw ? "true" : "false") << '}';
                    first = false;
                }

                out << ']';
            } else if (const auto* local = partial->local()) {
                state = &local->state();
                out << ",\"timelineEvents\":" << local->timeline_events();
            }

            if (state && partial->game()) {
                fields = fields_json(*partial->game(), *state);
                class_index = std::to_string(partial->class_index());
            }
        }

        out << ",\"fields\":" << fields << ",\"classIndex\":" << class_index << ",\"state\":[";
        if (state && engine.scenario.record)
            for (std::size_t word = 0; word < state->size(); ++word) {
                if (word)
                    out << ',';

                out << static_cast<unsigned>((*state)[word]);
            }

        out << "]}";
    }

    out << "],\"cards\":[";
    for (std::size_t i = 0; i < engine.cards.size(); ++i) {
        const auto& card = *engine.cards[i];
        const auto place = [](const std::optional<std::size_t>& at) { return at ? std::to_string(*at) : "null"; };
        out << (i ? "," : "") << "{\"index\":" << i << ",\"name\":" << quote(card.config.name) << ",\"id\":\""
            << mac_string(card.tag.id()) << "\",\"className\":" << quote(card.config.class_name)
            << ",\"colour\":" << unsigned{card.config.colour} << ",\"marking\":" << card.config.marking
            << ",\"carrier\":" << place(card.config.carrier) << ",\"host\":" << place(card.host)
            << ",\"fields\":" << card.fields << ",\"classIndex\":" << card.class_index << '}';
    }

    const auto& log = engine.sim.log();
    out << "],\"logCount\":" << log.size() << ",\"events\":[";
    const auto begin = log.size() > 256 ? log.size() - 256 : 0;
    for (std::size_t i = begin; i < log.size(); ++i) {
        if (i != begin)
            out << ',';

        const auto& entry = log[i];
        out << "{\"id\":" << i
            << ",\"timeMs\":" << std::chrono::duration<double, std::milli>(entry.time.time_since_epoch()).count()
            << ",\"kind\":" << quote(schwi::detail::log_kind_name(entry.kind)) << ",\"source\":" << entry.source.value
            << ",\"target\":" << entry.target.value << ",\"payloadSize\":" << entry.payload_size << '}';
    }

    out << "]}";
    return out.str();
}

std::string Engine::coverage() const {
    std::string out = "[";

    for (const auto& [at, count] : applied)
        out += (out.size() > 1 ? ",[" : "[") + std::to_string(at.first) + ',' + std::to_string(at.second) + ',' +
               std::to_string(count) + ']';

    return out + ']';
}

std::string Engine::export_trace() const {
    schwi::VisualizationNamingRegistry names;
    names.state_key<State>("tet-device")
        .state<State>("TET device")
        .event_key<Act>("tet-action")
        .event<Act>("TET action")
        .event_key<schwi::PacketReceived>("radio-receive")
        .event<schwi::PacketReceived>("Radio receive");
    return schwi::visualization_json(m_impl->sim, names);
}

std::vector<std::uint8_t> Engine::decode_hex(const std::string& hex) {
    std::vector<std::uint8_t> out;
    int high = -1;
    for (const unsigned char c : hex) {
        if (std::isspace(c))
            continue;

        const int digit = c >= '0' && c <= '9'   ? c - '0'
                          : c >= 'a' && c <= 'f' ? c - 'a' + 10
                          : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                                 : -1;
        if (digit < 0)
            throw std::invalid_argument("package hex contains a non-hex character");

        if (high < 0)
            high = digit;
        else {
            out.push_back(static_cast<std::uint8_t>(high * 16 + digit));
            high = -1;
        }

        if (out.size() > Library::max_object_size)
            throw std::invalid_argument("package exceeds 64 KiB");
    }

    if (high >= 0)
        throw std::invalid_argument("package hex has an odd digit count");

    return out;
}

std::string Engine::inspect_package(const std::vector<std::uint8_t>& package) {
    const auto index = decode_package_index(package);
    std::ostringstream out;
    out << "{\"name\":" << quote(index.name) << ",\"revision\":" << index.revision
        << ",\"root\":" << quote(index.required_root == RootType::Full ? "full" : "partial")
        << ",\"classes\":[";
    for (std::size_t i = 0; i < index.classes.size(); ++i) {
        if (i)
            out << ',';

        const auto& type = index.classes[i];
        out << "{\"name\":" << quote(type.name) << ",\"root\":" << (type.root ? "true" : "false")
            << ",\"guest\":" << (type.guest ? "true" : "false") << ",\"requiredKeys\":[";
        for (std::size_t k = 0; k < type.required.size(); ++k) {
            if (k)
                out << ',';

            out << quote(index.keys[type.required[k]].name);
        }

        out << "],\"deviceTypes\":[";
        bool first = true;
        for (const auto& adapter : index.adapters)
            if (adapter.class_index == i) {
                if (!first)
                    out << ',';

                first = false;
                out << quote(adapter.device_type);
            }

        out << "]}";
    }

    out << "],\"keys\":[";
    for (std::size_t i = 0; i < index.keys.size(); ++i) {
        if (i)
            out << ',';

        const auto& key = index.keys[i];
        out << "{\"name\":" << quote(key.name) << ",\"min\":" << key.min << ",\"max\":" << key.max << ",\"labels\":[";
        for (std::size_t l = 0; l < key.labels.size(); ++l) {
            if (l)
                out << ',';

            out << "{\"name\":" << quote(key.labels[l].name) << ",\"value\":" << key.labels[l].value << '}';
        }

        out << "]}";
    }

    out << "]}";
    return out.str();
}
} // namespace bricks::tet::simulator
