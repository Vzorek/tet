#include "engine.hpp"

#include "bricks/tet/bayou/root_services.hpp"
#include "bricks/schwi/visualization.hpp"
#include "support/recording_hardware.hpp"
#include "support/root_console.hpp"
#include "support/schwi_common.hpp"

#include <algorithm>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <filesystem>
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
using Router = tet::test::Router;
using Transport = tet::test::SchwiTransport;
using Address = tet::test::SchwiAddress;
using Packet = tet::test::Packet;
using schwi::detail::append_json_string;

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

/// A private archive directory, removed after its histories and on constructor failure.
struct ArchiveDirectory {
    std::filesystem::path path;
    ArchiveDirectory() {
        static std::uint64_t serial = 0;
        for (unsigned attempt = 0; attempt < 1000; ++attempt) {
            path = std::filesystem::temp_directory_path() / ("tet-browser-" + std::to_string(++serial));
            if (std::filesystem::create_directory(path))
                return;
        }

        throw std::runtime_error("could not create simulator archive directory");
    }

    ~ArchiveDirectory() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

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
        Router router;
        std::unique_ptr<Node> node;
    };

    DeviceConfig config;
    std::size_t index;
    std::filesystem::path archive;
    std::optional<schwi::MovementHandle> movement;
    std::function<void(std::size_t)> on_objective_reached;
    std::uint64_t now = 0;
    std::uint64_t booted = 0;
    // As on a device: a 576 KiB journal (docs/storage.md).
    esp_partition_t journal{144 * 4096}, first{32 * 4096}, second{32 * 4096};
    std::mt19937_64 random;
    Transport transport;
    std::unique_ptr<Powered> powered;
    std::size_t frames = 0;

    Resident(DeviceConfig device, std::size_t index, std::uint32_t seed, std::filesystem::path archive)
        : config(std::move(device)), index(index), archive(std::move(archive)), random((std::uint64_t{seed} << 32) + index),
          transport(Address{static_cast<std::uint8_t>(index + 1)}) {}

    Node* node() const {
        return powered ? powered->node.get() : nullptr;
    }

    /// The device's own clock.
    std::uint64_t local() const {
        return now - booted;
    }

    /// `mac_of` gives a device's MAC by its index.
    void switch_on(std::function<std::uint64_t(std::size_t)> mac_of) {
        booted = now;
        Node::RootServices services;

        if (index == 0)
            services =
                bayou::file_root_services(archive, {.class_arena_bytes = bayou::SessionGame::arena_bytes,
                                                    .total_arena_bytes = (PackageIndex::max_classes + 1) *
                                                                         bayou::SessionGame::arena_bytes});

        powered.reset(new Powered{.router = Router(transport, Router::Config{.ttl = tet::fixed_flood_ttl}), .node = {}});
        powered->node = std::make_unique<Node>(
            Node::Storage{.journal = &journal, .first_library = &first, .second_library = &second}, config.mac,
            config.device_type, config.class_name, Router::max_payload_size, index == 0,
            [this] { return random(); }, RootType::Full, std::move(services));
        auto& node = *powered->node;

        node.send = [this](const std::vector<std::uint8_t>& bytes, std::uint8_t ttl) {
            ++frames;
            powered->router.send(packet(bytes), ttl);
        };
        node.send_nearby = [this](const std::vector<std::uint8_t>& bytes) {
            ++frames;
            powered->router.send(packet(bytes), tet::nearby_ttl);
        };
        transport.register_callback([this](Packet received) {
            if (powered)
                powered->router.handle_packet(std::move(received));
        });
        powered->router.register_callback([this, mac_of = std::move(mac_of)](Packet received) {
            if (received.source.value > 0)
                powered->node->receive(mac_of(received.source.value - 1), received.payload, local(), received.rssi);
        });
    }

    void switch_off() {
        powered.reset();
    }

    static Packet packet(const std::vector<std::uint8_t>& bytes) {
        return {.source = {}, .target = Transport::broadcast_address(), .source_seq = 0, .payload = bytes};
    }

    void bind(schwi::Context& context) {
        now = std::chrono::duration_cast<std::chrono::milliseconds>(context.now().time_since_epoch()).count();
        transport.bind(context);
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
            .record = scenario.record ? schwi::Config::Record::Ram : schwi::Config::Record::Off};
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
    /// The longest a game is simulated: a day.
    static constexpr std::uint64_t max_ms = 24 * 3600 * 1000;

    std::vector<std::uint8_t> package;
    Scenario scenario;
    PackageIndex index;
    schwi::Simulation sim;
    ArchiveDirectory archive;
    std::vector<schwi::TypedDeviceHandle<State>> devices;
    std::vector<std::uint64_t> macs;
    tet::test::RootConsole console{[this](auto run) { act(0, std::move(run)); }};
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

        for (const auto& device : scenario.devices)
            add_device(device);

        if (scenario.session)
            create_session();

        schedule_poll();
        tick();
    }

    ~Impl() {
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
                            state.resident->transport.handle_radio_receive(packet.payload, dbm(packet.rssi));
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

        added = std::make_unique<Resident>(device, i, scenario.seed, archive.path);
        macs.push_back(device.mac);
        devices.push_back(sim.add_device(type));
        sim.set_position(devices.back(), {.x = device.x, .y = device.y});
        auto& resident = this->resident(i);
        resident.now = now;

        // Every device has the game from the start: its transfer over the radio is not simulated.
        resident.switch_on([this](std::size_t from) { return macs.at(from); });
        resident.node()->library().put(package);

        if (!device.on)
            resident.switch_off();

        return i;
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

        // A list of names for setup.names: the fewest it takes, numbered.
        for (const auto& key : index.keys) {
            if (key.kind != PackageIndex::KeyKind::Names)
                continue;

            auto& list = plan.names.emplace_back(Setup::Names{.key = key.key});

            for (std::uint32_t name = 1; name <= key.min; ++name)
                list.names.push_back(std::to_string(name));
        }

        // A device declares its class itself (`DeviceConfig::class_name`, given to its node); its row holds its values.
        for (std::size_t i = 0; i < devices.size(); ++i) {
            const auto& device = resident(i).config;
            Setup::Row entry{.match = Setup::Row::mac_match, .id = device.mac};

            for (const auto& [name, number] : device.values)
                entry.values.push_back(value(name, number));

            if (!entry.values.empty())
                plan.rows.push_back(std::move(entry));
        }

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
            throw std::runtime_error(resident(i).config.name + " is switched off");

        return *node;
    }

    void act(std::size_t i, std::function<void(Node&, std::uint64_t local)> run) {
        node(i);
        sim.at(std::chrono::milliseconds{now}, devices[i],
               Act{[this, i, run = std::move(run)](auto&) { run(node(i), resident(i).local()); }});
        sim.run_until(schwi::Simulation::TimePoint{std::chrono::milliseconds{now}});
    }

    void schedule_poll() {
        // Queue one group ahead, so external advanceTo chunk sizes cannot change trace IDs.
        for (std::size_t i = 0; i < devices.size(); ++i)
            sim.at(std::chrono::milliseconds{next_poll}, devices[i], Act{[this, i](auto&) {
                       auto& device = resident(i);

                       if (auto* node = device.node())
                           node->poll(device.local());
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

    if (on == static_cast<bool>(resident.powered))
        return;

    resident.now = engine.now;

    if (on) {
        resident.switch_on([&engine](std::size_t from) { return engine.macs.at(from); });
    } else {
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

void Engine::command(const std::string& name) {
    if (name != "create" && name != "start" && name != "pause")
        throw std::invalid_argument("command must be create, start or pause");

    m_impl->act(0, [&](Node& root, std::uint64_t local) {
        if (name == "create")
            root.create_session(m_impl->setup, local);

        if (name == "start")
            root.start(local);

        if (name == "pause")
            root.pause(local);
    });
    m_impl->tick();
}

std::string Engine::console(const std::string& line) {
    return m_impl->console.answer(m_impl->node(0), m_impl->macs[0], m_impl->resident(0).local(), line);
}

std::string Engine::read_frame() const {
    const auto& engine = *m_impl;
    std::ostringstream out;
    out << "{\"timeMs\":" << engine.now << ",\"range\":" << engine.scenario.range << ",\"devices\":[";
    for (std::size_t i = 0; i < engine.devices.size(); ++i) {
        if (i)
            out << ',';

        const auto& resident = engine.resident(i);
        const auto at = engine.sim.position(engine.devices[i]);
        out << "{\"index\":" << i << ",\"mac\":" << quote(mac_string(resident.config.mac))
            << ",\"name\":" << quote(resident.config.name) << ",\"className\":" << quote(resident.config.class_name)
            << ",\"deviceType\":" << quote(resident.config.device_type) << ",\"x\":" << at.x << ",\"y\":" << at.y
            << ",\"on\":" << (resident.powered ? "true" : "false");

        if (resident.movement) {
            const auto& status = resident.movement->status();
            out << ",\"objective\":" << status.objective << ",\"travelling\":" << (status.travelling ? "true" : "false")
                << ",\"taken\":" << (status.paused ? "true" : "false");
        }

        auto* const powered = resident.node();

        if (!powered) {
            out << ",\"status\":\"Off\",\"problem\":\"\",\"active\":false,\"provisioning\":false,\"error\":null,\"shown\":null,\"renders\":0,"
                   "\"inputsAccepted\":0,\"framesSent\":"
                << resident.frames << ",\"state\":[],\"fields\":[],\"classIndex\":null}";
            continue;
        }

        auto& node = *powered;
        const auto& hardware = node.hardware();
        out << ",\"status\":" << quote(status_name(node.status())) << ",\"problem\":" << quote(node.problem())
            << ",\"active\":" << (node.device().active() ? "true" : "false")
            << ",\"provisioning\":" << (node.provisioning() ? "true" : "false")
            << ",\"error\":" << (node.error() ? quote(std::string(tet::name(*node.error()))) : "null")
            << ",\"shown\":" << (hardware._shown ? quote(*hardware._shown) : "null")
            << ",\"renders\":" << hardware._renders << ",\"inputsAccepted\":" << node._events
            << ",\"framesSent\":" << resident.frames;
        const bayou::SessionGame::State* state = nullptr;
        std::string fields = "[]", class_index = "null";
        if (const auto* partial = node.partial()) {
            if (const auto* root = partial->root()) {
                state = &root->state();
                out << ",\"timelineEvents\":" << root->timeline_events();
            } else if (const auto* local = partial->local()) {
                state = &local->state();
                out << ",\"timelineEvents\":" << local->timeline_events();
            }

            if (state && partial->game()) {
                fields = fields_json(*partial->game(), *state);
                class_index = std::to_string(partial->class_index());
            }
        } else {
            // A history's owner is the place of the device's admission on the root, plus two; the root is 1.
            auto* control = engine.resident(0).node();
            const auto owner = i == 0      ? 1u
                               : control ? tet::test::owner_of(control->device().state(), resident.config.mac)
                                         : 0u;

            if (const auto* history = owner ? node.owner(owner) : nullptr; history && history->valid())
                state = &history->last_view();

            if (const auto* full = node.full(); full && full->root())
                state = &full->root()->state();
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
        << ",\"allowPause\":" << (index.allow_pause ? "true" : "false") << ",\"classes\":[";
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
