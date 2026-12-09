#include "engine.hpp"

#include "bricks/tet/bayou/root_services.hpp"
#include "bricks/schwi/visualization.hpp"
#include "support/recording_hardware.hpp"
#include "support/schwi_common.hpp"

#include <algorithm>
#include <cmath>
#include <cctype>
#include <filesystem>
#include <functional>
#include <iomanip>
#include <set>
#include <sstream>
#include <stdexcept>

namespace bricks::tet::simulator {
namespace {
using namespace std::chrono_literals;
namespace schwi = bricks::schwi;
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

struct Resident {
    DeviceConfig config;
    std::uint64_t now = 0;
    esp_partition_t journal{32 * 4096}, first{32 * 4096}, second{32 * 4096};
    std::mt19937_64 random;
    Transport transport;
    Router router;
    std::unique_ptr<Node> node;
    std::size_t frames = 0;

    Resident(DeviceConfig device, std::size_t index, std::uint32_t seed, std::filesystem::path archive,
             const std::vector<std::uint64_t>& macs)
        : config(std::move(device)), random((std::uint64_t{seed} << 32) + index),
          transport(Address{static_cast<std::uint8_t>(index + 1)}),
          router(transport, Router::Config{.ttl = tet::fixed_flood_ttl}) {
        Node::RootServices services;
        if (index == 0)
            services =
                bayou::file_root_services(std::move(archive), {.class_arena_bytes = bayou::SessionGame::arena_bytes,
                                                               .total_arena_bytes = (PackageIndex::max_classes + 1) *
                                                                                    bayou::SessionGame::arena_bytes});

        node = std::make_unique<Node>(
            Node::Storage{.journal = &journal, .first_library = &first, .second_library = &second}, config.mac,
            config.device_type, Router::max_payload_size, index == 0, [this] { return random(); }, RootType::Full,
            std::move(services));
        node->send = [this](const std::vector<std::uint8_t>& bytes, std::uint8_t ttl) {
            ++frames;
            router.send(packet(bytes), ttl);
        };
        node->send_nearby = [this](const std::vector<std::uint8_t>& bytes) {
            ++frames;
            router.send(packet(bytes), 0);
        };
        transport.register_callback([this](Packet received) { router.handle_packet(std::move(received)); });
        router.register_callback([this, macs](Packet received) {
            if (received.source.value > 0 && received.source.value <= macs.size())
                node->receive(macs[received.source.value - 1], received.payload, now);
        });
    }

    static Packet packet(const std::vector<std::uint8_t>& bytes) {
        return {.source = {}, .target = Transport::broadcast_address(), .source_seq = 0, .payload = bytes};
    }

    void bind(schwi::Context& context) {
        now = std::chrono::duration_cast<std::chrono::milliseconds>(context.now().time_since_epoch()).count();
        transport.bind(context);
    }
};
struct State {
    std::unique_ptr<Resident> resident;
};

schwi::Config radio_config(const Scenario& scenario) {
    if (!std::isfinite(scenario.range) || scenario.range <= 0 || scenario.range > 1'000'000)
        throw std::invalid_argument("range must be in (0,1000000]");

    if (scenario.delivery_delay_ms > 1000)
        throw std::invalid_argument("deliveryDelayMs must be at most 1000");

    return {.radio = {.rssi_from_distance = [](double distance) { return -30.0 - distance; },
                      .reachability_threshold = -30.0 - scenario.range,
                      .delivery_delay = std::chrono::milliseconds{scenario.delivery_delay_ms}},
            .seed = scenario.seed};
}
} // namespace

struct Engine::Impl {
    Scenario scenario;
    schwi::Simulation sim;
    ArchiveDirectory archive;
    std::vector<schwi::TypedDeviceHandle<State>> devices;
    std::uint64_t setup = 0;
    std::uint64_t now = 0;
    std::uint64_t next_poll = 0;

    Impl(std::vector<std::uint8_t> package, Scenario config)
        : scenario(std::move(config)), sim(radio_config(scenario)) {
        if (scenario.devices.empty() || scenario.devices.size() > 64)
            throw std::invalid_argument("a scenario needs 1 to 64 devices");

        if (scenario.poll_ms < 10 || scenario.poll_ms > 1000)
            throw std::invalid_argument("pollMs must be between 10 and 1000");

        if (package.size() < 2 || package[1] != 4)
            throw std::invalid_argument("the simulator requires a version 4 runtime package");

        const auto index = decode_package_index(package);
        std::set<std::uint64_t> unique;
        std::vector<std::uint64_t> macs;
        Setup plan{.name = "Browser simulation", .revision = 1, .game = index.name, .entries = {}};
        for (std::size_t i = 0; i < scenario.devices.size(); ++i) {
            auto& device = scenario.devices[i];
            coordinate(device.x);
            coordinate(device.y);
            if (!device.mac)
                device.mac = 0x020000000000ULL + i;

            if (device.mac > 0xffffffffffffULL || !unique.insert(device.mac).second)
                throw std::invalid_argument("device MACs must be unique 48-bit values");

            if (device.name.empty())
                device.name = i == 0 ? "Root" : "Device " + std::to_string(i);

            macs.push_back(device.mac);
            Setup::Entry entry{.mac = device.mac, .class_name = device.class_name, .values = {}};
            for (const auto& [name, value] : device.values) {
                const auto key = std::find_if(index.keys.begin(), index.keys.end(),
                                              [&](const auto& key) { return key.name == name; });
                if (key == index.keys.end())
                    throw std::invalid_argument("unknown setup key: " + name);

                entry.values.push_back({.key = key->key, .value = value});
            }

            // An empty class leaves an organizer/control-only root or an unassigned relay.
            if (!device.class_name.empty())
                plan.entries.push_back(std::move(entry));
        }

        const auto type = sim.add_device_class(
            [this, macs, i = std::size_t{0}]() mutable {
                const auto n = i++;
                return State{std::make_unique<Resident>(scenario.devices[n], n, scenario.seed, archive.path, macs)};
            },
            schwi::on<Act>([](schwi::Context& ctx, State& state, const Act& act) {
                state.resident->bind(ctx);
                act.run(ctx);
            }),
            schwi::on<schwi::PacketReceived>(
                [](schwi::Context& ctx, State& state, const schwi::PacketReceived& packet) {
                    state.resident->bind(ctx);
                    state.resident->transport.handle_radio_receive(packet.payload);
                }));
        for (std::size_t i = 0; i < scenario.devices.size(); ++i) {
            devices.push_back(sim.add_device(type));
            sim.set_position(devices.back(), {.x = scenario.devices[i].x, .y = scenario.devices[i].y});
            resident(i).node->library().put(package);
        }

        setup = resident(0).node->library().put(encode(plan));
        act(0, [&] { resident(0).node->create_session(setup, now); });
        next_poll = scenario.poll_ms;
        schedule_poll();
        tick();
    }

    ~Impl() {
        // Close full-root history files before removing their private transient directory.
        for (std::size_t i = 0; i < devices.size(); ++i)
            resident(i).node.reset();
    }

    Resident& resident(std::size_t i) {
        if (i >= devices.size())
            throw std::out_of_range("device index is outside the roster");

        return *sim.state(devices[i]).resident;
    }

    const Resident& resident(std::size_t i) const {
        return const_cast<Impl*>(this)->resident(i);
    }

    void act(std::size_t i, std::function<void()> run) {
        resident(i);
        sim.at(std::chrono::milliseconds{now}, devices[i], Act{[run = std::move(run)](auto&) { run(); }});
        sim.run_until(schwi::Simulation::TimePoint{std::chrono::milliseconds{now}});
    }

    void schedule_poll() {
        // Queue one group ahead, so external advanceTo chunk sizes cannot change trace IDs.
        for (std::size_t i = 0; i < devices.size(); ++i)
            sim.at(std::chrono::milliseconds{next_poll}, devices[i],
                   Act{[this, i](auto&) { resident(i).node->poll(next_poll); }});
    }

    void tick() {
        for (std::size_t i = 0; i < devices.size(); ++i)
            resident(i).node->tick(now);
    }
};

Engine::Engine(std::vector<std::uint8_t> package, Scenario scenario)
    : m_impl(std::make_unique<Impl>(std::move(package), std::move(scenario))) {}
Engine::~Engine() = default;

void Engine::advance_to(double ms) {
    auto& engine = *m_impl;
    if (!std::isfinite(ms) || ms < engine.now || ms > 60'000 || std::floor(ms) != ms)
        throw std::invalid_argument("advanceTo needs integer milliseconds between the current time and 60000");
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

bool Engine::dispatch(std::size_t device, const std::string& input) {
    if (input.empty() || input.size() > 256)
        throw std::invalid_argument("input names need 1 to 256 bytes");

    bool accepted = false;
    m_impl->act(device, [&] { accepted = m_impl->resident(device).node->input(input, m_impl->now); });
    m_impl->tick();
    return accepted;
}

void Engine::move(std::size_t device, double x, double y) {
    coordinate(x);
    coordinate(y);
    auto& resident = m_impl->resident(device);
    m_impl->sim.set_position(m_impl->devices[device], {.x = x, .y = y});
    resident.config.x = x;
    resident.config.y = y;
}

void Engine::command(const std::string& name) {
    if (name != "create" && name != "start" && name != "pause")
        throw std::invalid_argument("command must be create, start or pause");

    m_impl->act(0, [&] {
        auto& root = *m_impl->resident(0).node;
        if (name == "create")
            root.create_session(m_impl->setup, m_impl->now);

        if (name == "start")
            root.start(m_impl->now);

        if (name == "pause")
            root.pause(m_impl->now);
    });
    m_impl->tick();
}

std::string Engine::read_frame() const {
    const auto& engine = *m_impl;
    std::ostringstream out;
    out << "{\"timeMs\":" << engine.now << ",\"range\":" << engine.scenario.range << ",\"devices\":[";
    for (std::size_t i = 0; i < engine.devices.size(); ++i) {
        if (i)
            out << ',';

        const auto& resident = engine.resident(i);
        auto& node = *resident.node;
        const auto& hardware = node.hardware();
        out << "{\"index\":" << i << ",\"mac\":" << quote(mac_string(resident.config.mac))
            << ",\"name\":" << quote(resident.config.name) << ",\"className\":" << quote(resident.config.class_name)
            << ",\"x\":" << resident.config.x << ",\"y\":" << resident.config.y
            << ",\"status\":" << quote(status_name(node.status())) << ",\"problem\":" << quote(node.problem())
            << ",\"active\":" << (node.device().active() ? "true" : "false")
            << ",\"error\":" << (node.error() ? quote(std::string(tet::name(*node.error()))) : "null")
            << ",\"shown\":" << (hardware._shown ? quote(*hardware._shown) : "null")
            << ",\"hardwareTicks\":" << hardware._ticks << ",\"inputsAccepted\":" << node._events
            << ",\"framesSent\":" << resident.frames;
        const bayou::SessionGame::State* state = nullptr;
        if (const auto* partial = node.partial()) {
            if (const auto* root = partial->root()) {
                state = &root->state();
                out << ",\"notices\":" << root->notices();
            } else if (const auto* local = partial->local()) {
                state = &local->state();
                out << ",\"notices\":" << local->notices();
            }
        } else {
            // Logical owner IDs are sorted one-based roster positions + 1, root is 1.
            std::vector<std::uint64_t> sorted;
            for (const auto& device : engine.scenario.devices)
                if (!device.class_name.empty() && device.mac != engine.scenario.devices[0].mac)
                    sorted.push_back(device.mac);

            std::sort(sorted.begin(), sorted.end());
            const auto pos = std::find(sorted.begin(), sorted.end(), resident.config.mac);
            const auto owner = i == 0 ? 1u : static_cast<unsigned>(pos - sorted.begin() + 2);
            if (const auto* history = node.owner(owner); history && history->valid())
                state = &history->last_view();

            if (const auto* full = node.full(); full && full->root())
                state = &full->root()->state();
        }

        out << ",\"state\":[";
        if (state)
            for (std::size_t word = 0; word < state->size(); ++word) {
                if (word)
                    out << ',';

                out << (*state)[word];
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
        out << "{\"name\":" << quote(type.name) << ",\"singleton\":" << (type.singleton ? "true" : "false")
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
