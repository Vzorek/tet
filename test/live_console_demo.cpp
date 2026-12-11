// A full root's console on a pseudo-terminal, for trying the organizer's live view (admin/docs/live-view.md) without
// boards: the full-charging example runs through Node over the Schwi radio in real time, a base root, two chargers and
// two packs, and the packs keep walking from one charger to the other. Or raid-boss does, a boss root, two altars and two
// shrines, with conflicts to decide from when the shrines were out of reach (`conflict`). The root's console answers `status`, the
// library's read-only queries (`games`, `read`), the views' (`device`, `fields`, `encounters`), linking's (`devices`,
// `link`, `unlink`, `blink`), shared values' (`share`, `conflicts`), an upload's (`drop`, `data`, `put`, `has`), `create`, `load` and `start`/`pause`, as the
// firmware does, so the admin service can open the printed terminal as its root serial path.
//
//   live_console_demo <bayou-js-dir> [link] [raid-boss]
//
// prints the terminal's path (and links `link` to it) and runs until interrupted; when the admin disconnects it offers a
// new terminal, as the admin makes its terminal exclusive. Not a test: nothing is checked.
#include "bricks/tet/bayou/root_services.hpp"
#include "bricks/tet/console_library.hpp"
#include "bricks/tet/console_linking.hpp"
#include "bricks/tet/console_params.hpp"
#include "bricks/tet/console_views.hpp"
#include "../devices/common/corrections_console.hpp"
#include "support/recording_hardware.hpp"
#include "support/runtime_packages.hpp"
#include "support/schwi_common.hpp"

#include <chrono>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <fcntl.h>
#include <filesystem>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <termios.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

namespace tet = bricks::tet;
namespace bayou = tet::bayou;
using namespace tet::test;

enum : std::size_t { Root, ChargerA, ChargerB, Pat, Quin, Count };

/// Whether it is raid-boss: its altars stand where the chargers do, its shrines where the packs.
bool raid = false;
std::filesystem::path archive;

constexpr std::uint64_t mac(std::size_t index) {
    return 0x02'00'00'00'00'00ULL + index;
}

std::optional<std::int8_t> dbm(double rssi) {
    if (std::isnan(rssi))
        return std::nullopt;

    return static_cast<std::int8_t>(std::clamp(std::lround(rssi), -128l, 127l));
}

struct Act {
    std::function<void(std::uint64_t local_ms)> run;
};

/// One device, as in full_neighbor_schwi_tests: a Node with a 576 KiB journal on the Schwi radio.
struct Resident {
    std::size_t index;
    std::chrono::milliseconds now{0};
    esp_partition_t journal{144 * 4096}, first{32 * 4096}, second{32 * 4096};
    std::mt19937_64 random;
    SchwiTransport transport;
    std::unique_ptr<Router> router;
    std::unique_ptr<tet::test::Node> node;

    Resident(std::size_t i, const char* kind)
        : index(i), random(i), transport(SchwiAddress{.value = static_cast<std::uint8_t>(i + 1)}) {
        router = std::make_unique<Router>(transport, Router::Config{.ttl = tet::fixed_flood_ttl});
        tet::test::Node::RootServices services;

        if (index == Root)
            services =
                bayou::file_root_services(archive, {.class_arena_bytes = bayou::SessionGame::arena_bytes,
                                                         .total_arena_bytes = 2 * bayou::SessionGame::arena_bytes});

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
        transport.register_callback([this](Packet packet) { router->handle_packet(packet); });
    }

    std::uint64_t local() const {
        return static_cast<std::uint64_t>(now.count()) + 1000 + 333'333 * index;
    }

    static Packet packet(const std::vector<std::uint8_t>& bytes) {
        return {.source = {}, .target = SchwiTransport::broadcast_address(), .source_seq = 0, .payload = bytes};
    }
};

struct State {
    std::unique_ptr<Resident> resident;
};

/// The field of full_neighbor_schwi_tests: 4 dB a metre from −30 dBm, reach ends at 6 m; the base in the middle.
struct Field {
    schwi::Simulation sim{{.radio = {.rssi_from_distance = [](double distance) { return -30.0 - 4 * distance; },
                                     .reachability_threshold = -54.0,
                                     .delivery_delay = 2ms}}};
    std::vector<schwi::TypedDeviceHandle<State>> nodes;
    std::chrono::milliseconds now{0};
    std::uint64_t setup = 0;

    explicit Field(const std::vector<std::uint8_t>& game) {
        const auto type = sim.add_device_class(
            [index = std::size_t{0}]() mutable {
                const auto i = index++;
                constexpr std::array charging{"base", "charger", "charger", "pack", "pack"};
                constexpr std::array raiding{"boss", "altar", "altar", "shrine", "shrine"};
                return State{.resident = std::make_unique<Resident>(i, raid ? raiding[i] : charging[i])};
            },
            schwi::on<Act>([](schwi::Context& ctx, State& state, const Act& act) {
                bind(ctx, *state.resident);
                act.run(state.resident->local());
            }),
            schwi::on<schwi::PacketReceived>([](schwi::Context& ctx, State& state, const schwi::PacketReceived& event) {
                bind(ctx, *state.resident);
                state.resident->transport.handle_radio_receive(event.payload, dbm(event.rssi));
            }));
        const std::array<schwi::Position, Count> at{{{0, 0}, {0, 5}, {0, -5}, {5, 0}, {-5, 0}}};

        for (std::size_t i = 0; i < Count; ++i) {
            nodes.push_back(sim.add_device(type));
            sim.set_position(nodes[i], at[i]);
        }

        const auto index = tet::decode_package_index(game);
        for (std::size_t i = 0; i < Count; ++i)
            node(i).library().put(game);

        tet::Setup plan{.name = "live demo", .revision = 1, .game = index.name};
        for (const auto& key : index.keys)
            plan.info.push_back({.key = key.key, .value = 100});

        setup = node(Root).library().put(tet::encode(plan));
    }

    static void bind(schwi::Context& ctx, Resident& resident) {
        resident.now = std::chrono::duration_cast<std::chrono::milliseconds>(ctx.now().time_since_epoch());
        resident.transport.bind(ctx);
    }

    tet::test::Node& node(std::size_t i) {
        return *sim.state(nodes[i]).resident->node;
    }

    std::uint64_t local(std::size_t i) {
        return sim.state(nodes[i]).resident->local();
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
};

/// The root's answer to one console line, as the firmware gives it; `upload` is what `data` brought so far.
std::string answer(Field& field, std::vector<std::uint8_t>& upload, const std::string& line) {
    auto& root = field.node(Root);
    const auto local = field.local(Root);
    const auto verb = line.substr(0, line.find(' '));

    try {
        if (verb == "status") {
            const auto& state = root.device().state();
            char out[256];
            std::snprintf(out, sizeof out, "TET STATUS mac=%012llx root=1 seq=%llu session=%016llx run=%016llx running=%d error=%s",
                          static_cast<unsigned long long>(mac(Root)), static_cast<unsigned long long>(state.seq),
                          static_cast<unsigned long long>(state.session), static_cast<unsigned long long>(state.run),
                          state.timeline.running(), root.error() ? std::string(tet::name(*root.error())).c_str() : "none");
            return out;
        }

        if (auto reply = tet::library_query(root.library(), line))
            return *reply;

        if (auto reply = tet::views_query(root.partial(), mac(Root), line, local))
            return *reply;

        const auto hex = line.substr(std::min(line.size(), verb.size() + 1));
        const auto id = [&] { return tet::detail::read_hex_number(hex); };
        const auto done = [&](std::uint64_t result) { return "TET OK " + verb + " " + tet::detail::hex_number(result); };

        if (verb == "drop") {
            upload.clear();
            return done(0);
        }

        if (verb == "data") {
            for (std::size_t i = 0; i + 1 < hex.size(); i += 2)
                upload.push_back(static_cast<std::uint8_t>(tet::detail::read_hex_number(hex.substr(i, 2))));

            return done(upload.size());
        }

        if (verb == "put")
            return done(root.library().put(std::exchange(upload, {})));

        if (verb == "has")
            return done(root.library().contains(id()));

        // What may send does so in the simulation, through which a refusal does not pass.
        std::optional<std::string> reply, refusal;
        char* text = nullptr;
        std::size_t size = 0;
        auto* const console = std::exchange(stdout, open_memstream(&text, &size)); // What it prints before its answer.
        field.act(Root, [&](tet::test::Node& n, std::uint64_t at) {
            try {
                if (verb == "create") {
                    reply = done(n.create_session(id(), at));
                } else if (verb == "load") {
                    n.load_session(id(), at);
                    reply = done(0);
                } else if (verb == "start" || verb == "pause") {
                    verb == "start" ? n.start(at) : n.pause(at);
                    reply = done(0);
                } else if (verb == "share" || verb == "conflicts") {
                    tet::Words in(hex);
                    reply = done(verb == "share" ? corrections_console::share(n, in, at)
                                                 : corrections_console::conflicts(n, in, at));
                } else {
                    reply = tet::linking_command(n, line, at);

                    if (!reply)
                        reply = tet::params_command(n, line, at);
                }
            } catch (const std::exception& error) {
                refusal = error.what();
            }
        });
        std::fclose(std::exchange(stdout, console));
        const std::string lines = text;
        std::free(text);

        if (!reply)
            throw std::runtime_error(refusal.value_or("unknown command"));

        return lines + *reply;
    } catch (const std::exception& error) {
        return "TET ERROR " + verb + ": " + error.what();
    }
}

/**
 * Two conflicts to decide, over the boss's hit points. The first shrine is out of reach while the organizer heals the
 * boss, and nurses and mends what is no longer badly hurt. The second is while the boss is killed and the organizer revives
 * it, but had healed it before.
 */
void conflict(Field& field) {
    const auto hp = [&] { return field.node(Root).partial()->root()->order()->values()[0].value; };
    const auto share = [&](int amount) {
        field.act(Root, [&](tet::test::Node& n, std::uint64_t local) {
            n.change(std::vector<tet::shared::Part>{{tet::shared::Operation::Add, 0, amount}}, local);
        });
        field.pass(3000ms);
    };
    const auto press = [&](std::size_t i, const char* event) {
        field.act(i, [&](tet::test::Node& n, std::uint64_t local) { require(n.input(event, local), event); });
        field.pass(1000ms);
    };
    // Long enough that what settles itself has.
    const auto away = [&](std::size_t i, auto&& meanwhile) {
        const auto home = field.sim.position(field.nodes[i]);
        field.sim.set_position(field.nodes[i], {1000, 1000});
        meanwhile();
        field.sim.set_position(field.nodes[i], home);
        field.pass(120'000ms);
    };

    share(-920);
    away(Pat, [&] {
        share(+500);
        press(Pat, "nurse");
        press(Pat, "mend");
    });
    away(Quin, [&] {
        press(Quin, "heal");
        share(-hp());
        press(Root, "revive");
    });
}

/// Where the packs are at `seconds` into the walk: each a minute's round, Pat at charger A then B, Quin the other way.
schwi::Position walk(std::size_t pack, double seconds) {
    const auto phase = std::fmod(seconds + (pack == Quin ? 30.0 : 0.0), 60.0);
    const schwi::Position home = pack == Pat ? schwi::Position{5, 0} : schwi::Position{-5, 0};

    if (phase < 20)
        return {pack == Pat ? 1.0 : -1.0, 5};

    if (phase >= 30 && phase < 50)
        return {pack == Pat ? 1.0 : -1.0, -5};

    return home;
}

/// A new pseudo-terminal in raw mode, its master side nonblocking; prints its path and points `link` at it.
int open_terminal(const std::string& link) {
    const int terminal = posix_openpt(O_RDWR | O_NOCTTY);
    require(terminal >= 0 && grantpt(terminal) == 0 && unlockpt(terminal) == 0, "a pseudo-terminal");
    const std::string path = ptsname(terminal);
    // Raw, so the admin's commands are not echoed back before it sets the mode itself.
    const int slave = open(path.c_str(), O_RDWR | O_NOCTTY);
    termios raw{};
    tcgetattr(slave, &raw);
    cfmakeraw(&raw);
    tcsetattr(slave, TCSANOW, &raw);
    close(slave);
    fcntl(terminal, F_SETFL, fcntl(terminal, F_GETFL) | O_NONBLOCK);

    if (!link.empty()) {
        std::filesystem::remove(link);
        std::filesystem::create_symlink(path, link);
    }

    std::printf("root console on %s\n", path.c_str());
    std::fflush(stdout);
    return terminal;
}

} // namespace

int main(int argc, char** argv) {
    require(argc >= 2 && argc <= 4, "usage: live_console_demo <bayou-js-dir> [link] [raid-boss]");
    char pattern[] = "/tmp/tet-live-demo-XXXXXX";
    const char* directory = mkdtemp(pattern);
    require(directory != nullptr, "a temporary archive directory");
    archive = std::filesystem::path(directory) / "root";

    const std::string link = argc > 2 ? argv[2] : "";
    raid = argc == 4 && std::string(argv[3]) == "raid-boss";
    int terminal = open_terminal(link);
    std::vector<std::uint8_t> upload;
    Field field(read_package(argv[1], raid ? "raid-boss" : "full-charging"));
    field.act(Root, [&](tet::test::Node& n, std::uint64_t local) { n.create_session(field.setup, local); });
    field.pass(raid ? 6000ms : 3000ms);
    for (const auto i : {Pat, Quin}) {
        field.node(i).hardware().set("button", 0);
        field.node(i).hardware().set("battery", 80);
    }

    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });

    if (raid) {
        field.pass(3000ms);
        conflict(field);
    }

    const auto start = std::chrono::steady_clock::now();
    std::string pending;
    bool connected = false;
    for (;;) {
        const auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        for (const auto pack : raid ? std::vector<std::size_t>{} : std::vector<std::size_t>{Pat, Quin})
            field.sim.set_position(field.nodes[pack], walk(pack, elapsed));

        field.pass(100ms);
        char buffer[512];
        ssize_t count;
        while ((count = read(terminal, buffer, sizeof buffer)) > 0) {
            pending.append(buffer, static_cast<std::size_t>(count));
            connected = true;
        }

        // The admin closed the terminal: it stays exclusive while this side is open, so offer a new one.
        if (count < 0 && errno == EIO && connected) {
            close(terminal);
            terminal = open_terminal(link);
            connected = false;
            pending.clear();
        }

        for (std::size_t end; (end = pending.find_first_of("\r\n")) != std::string::npos;) {
            const auto line = pending.substr(0, end);
            pending.erase(0, end + 1);
            if (line.empty())
                continue;

            const auto reply = answer(field, upload, line) + "\r\n";
            for (std::size_t sent = 0; sent < reply.size();) {
                const auto written = write(terminal, reply.data() + sent, reply.size() - sent);
                if (written > 0)
                    sent += static_cast<std::size_t>(written);
            }
        }

        // Keep the simulation near real time: sleep off what is left of the 100 ms step.
        const auto behind = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() - elapsed;
        if (behind < 0.1)
            std::this_thread::sleep_for(std::chrono::duration<double>(0.1 - behind));
    }
}
