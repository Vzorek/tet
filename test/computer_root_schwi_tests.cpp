// The full root on a computer, its radio a board at the computer's USB (docs/full-root.md#on-a-computer), over the Schwi radio: the
// raid-boss example with a boss root, two altars and two shrines, as live_console_demo plays it. The same play runs
// twice, once with the root on its own board, once with the root on the computer and a board that only carries its messages
// (`gateway::Board`), its serial line a pair of buffers a pass apart. Both leave the same conflicts, the same copies of
// devices and a correction delivered alike. Then, with the root on the computer: its radio unplugged for a minute while a
// shrine heals, which the root learns once it is plugged in again; the computer restarted, which keeps every copy and
// conflict from its journal file; and a board other than its own refused. Last, a board that also plays (`gateway 2`):
// its own device, a shrine, joins the root on the computer over the line, plays with the others, and is known on the
// air under its own MAC beside the root's identity; isolated, it reaches the root neither over the air nor over the line,
// and back in reach the root learns what it did meanwhile.
#include "bricks/tet/node.hpp"
#include "bricks/tet/radio/gateway.hpp"
#include "../computer/computer_root.hpp"
#include "support/recording_hardware.hpp"
#include "support/runtime_packages.hpp"
#include "support/schwi_common.hpp"

#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace tet = bricks::tet;
namespace gateway = tet::gateway;
using namespace tet::test;
using ComputerRoot = tet::computer::ComputerRoot;

enum : std::size_t { Root, AltarA, AltarB, Pat, Quin, Count };

/// Whether the root runs on the computer, its board a gateway.
bool via_gateway = false;
/// Whether that board also plays, as a shrine.
bool gateway_plays = false;

/// Universally administered, as a maker's: the root on the computer is the gateway's with the local bit set.
constexpr std::uint64_t mac(std::size_t index) {
    return 0x10'00'00'00'00'00ULL + index;
}

/// The root's identity on the air: its own board's MAC, or the one derived from its gateway's.
std::uint64_t root_mac() {
    return via_gateway ? gateway::root_identity(mac(Root)) : mac(Root);
}

/// The gateway's mesh as the root on the computer sends: from the mesh's alias, and nothing while the board is isolated,
/// as gateway_mode's Gated.
struct RootSide {
    MeshNetwork& network;
    const bool& isolated;

    bool writable(std::uint8_t priority) const {
        return network.writable(priority);
    }

    bricks::disnet::mesh::SendResult send(const bricks::disnet::mesh::SendOptions& options,
                                          std::span<const std::uint8_t> payload) {
        if (isolated)
            return bricks::disnet::mesh::SendResult::Queued;

        return network.send(options, payload, MeshNetwork::Mesh::From::Alias);
    }
};

std::optional<std::int8_t> dbm(double rssi) {
    if (std::isnan(rssi))
        return std::nullopt;

    return static_cast<std::int8_t>(std::clamp(std::lround(rssi), -128l, 127l));
}

/// The board's USB: a line each way, a pass apart, and whether it is plugged in.
struct Usb {
    bool plugged = true;
    std::string to_board, to_computer;
};

Usb usb;

struct Act {
    std::function<void(std::uint64_t local_ms)> run;
};

/// One station: a device's Node, or, for the via_gateway root, the board that carries the computer root's messages, and
/// with `gateway_plays` also a shrine's Node.
struct Resident {
    std::size_t index;
    std::chrono::milliseconds now{0};
    esp_partition_t journal{144 * 4096};
    bricks::tet::MemoryFileStore library_files{64 * 4096};
    std::mt19937_64 random;
    std::unique_ptr<MeshNetwork> network;
    std::unique_ptr<RootSide> root_side;
    std::unique_ptr<tet::test::Node> node;
    std::unique_ptr<gateway::Board<RootSide>> board;
    /// The board's `isolate 1`: it neither sends nor hears on the air, nor does the line carry its device's messages.
    bool isolated = false;

    Resident(std::size_t i, const char* kind) : index(i), random(i) {
        const bool gateway = index == Root && via_gateway;
        network = std::make_unique<MeshNetwork>(
            mac(index), [this] { return local(); },
            MeshNetwork::Mesh::Config{.alias = gateway ? gateway::station(gateway::root_identity(mac(index)))
                                                       : bricks::disnet::mesh::StationId{}});

        if (gateway) {
            root_side = std::make_unique<RootSide>(*network, isolated);
            board = std::make_unique<gateway::Board<RootSide>>(*root_side, [](std::string_view line) {
                if (usb.plugged)
                    (usb.to_computer += line) += '\n';
            });
            network->receive = [this](const bricks::disnet::mesh::Received& message) {
                if (!isolated)
                    board->heard(message, gateway::station(gateway::root_identity(mac(index))));
            };

            if (!gateway_plays)
                return;

            kind = "shrine";
        }

        node = std::make_unique<tet::test::Node>(
            tet::test::Node::Storage{.journal = &journal, .library = &library_files},
            mac(index), "generic", kind, MeshNetwork::payload_bytes, index == Root && !gateway,
            [this] { return random(); }, tet::RootType::Full);
        network->serve(*node);

        if (!gateway)
            return;

        // The device the board plays: on the air under the board's MAC, and to the root over the line.
        node->send = [this](const bricks::disnet::mesh::SendOptions& options, std::span<const std::uint8_t> payload) {
            board->own(options, payload, local());
            return isolated ? bricks::disnet::mesh::SendResult::Queued : network->send(options, payload);
        };
        network->receive = [this](const bricks::disnet::mesh::Received& message) {
            if (isolated)
                return;

            node->receive(message);
            board->heard(message, gateway::station(gateway::root_identity(mac(index))));
        };
        board->play(mac(index), gateway::root_identity(mac(index)),
                    [this](const bricks::disnet::mesh::Received& message) { node->receive(message); },
                    [this] { return isolated; });
    }

    std::uint64_t local() const {
        return static_cast<std::uint64_t>(now.count()) + 1000 + 333'333 * index;
    }

    /// The board's pass: the computer's lines, then its queue.
    void carry(std::uint64_t at) {
        const auto lines = std::exchange(usb.to_board, {});

        for (std::size_t start = 0, end; (end = lines.find('\n', start)) != std::string::npos; start = end + 1) {
            const auto line = std::string_view(lines).substr(start, end - start);

            if (!board->command(line, at, {.mac = mac(Root), .type = "generic", .air = network->air_heard()}))
                (usb.to_computer += "TET ERROR ") += std::string(line.substr(0, line.find(' '))) + ": gateway mode\n";
        }

        board->poll(at);
    }
};

struct State {
    std::unique_ptr<Resident> resident;
};

/// The field of live_console_demo: 4 dB a metre from −30 dBm, reach ends at 6 m; the boss in the middle.
struct Field {
    schwi::Simulation sim{{.radio = {.rssi_from_distance = [](double distance) { return -30.0 - 4 * distance; },
                                     .reachability_threshold = -54.0,
                                     .delivery_delay = 2ms}}};
    std::vector<schwi::TypedDeviceHandle<State>> nodes;
    std::chrono::milliseconds now{0};
    std::filesystem::path folder;
    std::unique_ptr<ComputerRoot> computer;
    std::unique_ptr<tet::computer::RootConsole<tet::test::Node>> console;
    std::vector<std::uint8_t> game;

    Field(const std::vector<std::uint8_t>& package, std::filesystem::path work) : folder(std::move(work)), game(package) {
        usb = {};
        const auto type = sim.add_device_class(
            [index = std::size_t{0}]() mutable {
                const auto i = index++;
                constexpr std::array raiding{"game", "altar", "altar", "shrine", "shrine"};
                return State{.resident = std::make_unique<Resident>(i, raiding[i])};
            },
            schwi::on<Act>([](schwi::Context& ctx, State& state, const Act& act) {
                bind(ctx, *state.resident);
                act.run(state.resident->local());
            }),
            schwi::on<schwi::PacketReceived>([](schwi::Context& ctx, State& state, const schwi::PacketReceived& event) {
                bind(ctx, *state.resident);
                state.resident->network->heard(mac(event.source.value), event.payload, dbm(event.rssi));
            }));
        const std::array<schwi::Position, Count> at{{{0, 0}, {0, 5}, {0, -5}, {5, 0}, {-5, 0}}};

        for (std::size_t i = 0; i < Count; ++i) {
            nodes.push_back(sim.add_device(type));
            sim.set_position(nodes[i], at[i]);
        }

        for (std::size_t i = 1; i < Count; ++i)
            node(i).library().put(game);

        if (via_gateway && gateway_plays)
            node(Root).library().put(game);

        if (via_gateway) {
            std::filesystem::remove_all(folder);
            start_computer();
            // The computer knows no board until it answers.
            require(computer->node() == nullptr, "a computer root without a board has no root yet");
            require(computer->answer("status", 0).starts_with("TET ERROR status:"), "and no status");
            pass(1000ms);
            require(computer->node() != nullptr && computer->linked(), "the board's first answer makes the root");
            std::ifstream kept(folder / "root");
            std::string identity;
            kept >> identity;
            require(identity == tet::detail::hex_number(gateway::root_identity(mac(Root)), 12),
                    "whose identity, derived from the board's MAC, is kept");
        } else {
            console = std::make_unique<tet::computer::RootConsole<tet::test::Node>>(
                [this](auto run) { act(Root, [&](tet::test::Node& n, std::uint64_t local) { run(n, local); }); });
        }

        with_root([&](auto& n, std::uint64_t) { n.library().put(game); });
        const auto index = tet::decode_package_index(game);
        tet::Setup plan{.number = 1, .name = "computer root", .game = index.name};

        for (const auto& key : index.keys)
            plan.info.push_back({.key = key.key, .value = 100});

        with_root([&](auto& n, std::uint64_t) { n.library().put(tet::encode(plan)); });
    }

    void start_computer() {
        computer = std::make_unique<ComputerRoot>(
            ComputerRoot::Config{.directory = folder,
                             .journal_bytes = 512 * 4096,
                             .library_bytes = 64 * 4096,
                             .class_name = "game",
                             .random = [engine = std::make_shared<std::mt19937_64>(7)] { return (*engine)(); },
                             .plays = gateway_plays},
            [](std::string_view line) {
                if (!usb.plugged)
                    return false;

                (usb.to_board += line) += '\n';
                return true;
            });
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

    std::uint64_t local(std::size_t i) {
        return resident(i).local();
    }

    /// Runs `action` at station `i`; for the root, on whichever runs it.
    void act(std::size_t i, std::function<void(std::uint64_t)> action) {
        now += 5ms;
        sim.at(now, nodes[i], Act{.run = std::move(action)});
        sim.run_until(schwi::Simulation::TimePoint{now});
    }

    void act(std::size_t i, std::function<void(tet::test::Node&, std::uint64_t)> action) {
        act(i, std::function<void(std::uint64_t)>([this, i, action](std::uint64_t at) { action(node(i), at); }));
    }

    /// `action` on the root, a board's Node or the computer's.
    template <class F> void with_root(F&& action) {
        act(Root, std::function<void(std::uint64_t)>([&](std::uint64_t at) {
                if (via_gateway)
                    action(*computer->node(), at);
                else
                    action(node(Root), at);
            }));
    }

    /// A line on the root's console, and its answer.
    std::string answer(const std::string& line) {
        if (!via_gateway)
            return console->answer(node(Root), mac(Root), local(Root), line);

        std::string out;
        act(Root, std::function<void(std::uint64_t)>([&](std::uint64_t at) { out = computer->answer(line, at); }));
        return out;
    }

    void pass(std::chrono::milliseconds duration) {
        for (const auto end = now + duration; now < end; now += 20ms) {
            for (std::size_t i = 0; i < Count; ++i)
                sim.at(now + 20ms, nodes[i], Act{.run = [this, i](std::uint64_t at) { step(i, at); }});

            sim.run_until(schwi::Simulation::TimePoint{now + 20ms});
        }
    }

    void step(std::size_t i, std::uint64_t at) {
        if (i != Root || !via_gateway) {
            node(i).poll(at);
            return;
        }

        if (gateway_plays)
            node(Root).poll(at);

        resident(Root).carry(at);

        if (usb.plugged)
            computer->feed(std::exchange(usb.to_computer, {}), at);

        computer->poll(at);
    }

    void unplug() {
        usb = {.plugged = false, .to_board = {}, .to_computer = {}};
        computer->lost();
    }

    void plug() {
        usb.plugged = true;
    }

    std::int64_t hp() {
        std::int64_t out = 0;
        with_root([&](auto& n, std::uint64_t) { out = n.partial()->root()->order()->values()[0].value; });
        return out;
    }
};

/**
 * Two conflicts to decide, over the boss's hit points, as live_console_demo makes them. The first shrine is out of reach
 * while the organizer heals the boss, and nurses and mends what is no longer badly hurt. The second is while the boss is
 * killed and the organizer revives it, but had healed it before.
 */
void conflict(Field& field) {
    const auto share = [&](std::int64_t amount) {
        field.with_root([&](auto& n, std::uint64_t local) {
            n.change(std::vector<tet::shared::Part>{{tet::shared::Operation::Add, 0, static_cast<std::int32_t>(amount)}},
                     local);
        });
        field.pass(3000ms);
    };
    const auto press = [&](std::size_t i, const char* event) {
        if (i == Root)
            field.with_root([&](auto& n, std::uint64_t local) { require(n.input(event, local), event); });
        else
            field.act(i, [&](tet::test::Node& n, std::uint64_t local) { require(n.input(event, local), event); });

        field.pass(1000ms);
    };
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
        share(-field.hp());
        press(Root, "revive");
    });
}

/// Lines of an answer, the last its `TET OK`.
std::vector<std::string> lines(const std::string& text) {
    std::vector<std::string> out;
    std::istringstream in(text);

    for (std::string line; std::getline(in, line);)
        out.push_back(line);

    return out;
}

std::vector<std::string> words(const std::string& line) {
    std::vector<std::string> out;
    std::istringstream in(line);

    for (std::string word; in >> word;)
        out.push_back(word);

    return out;
}

/// The root's MAC as the word `root`: its board's, or the identity derived from its gateway's.
std::vector<std::string> rooted(std::vector<std::string> w) {
    for (auto& word : w)
        if (word == tet::detail::hex_number(root_mac(), 12))
            word = "root";

    return w;
}

/// The conflicts but when they happened, which moves by the gateway's milliseconds.
std::vector<std::string> conflicts(Field& field) {
    std::vector<std::string> out;

    for (const auto& line : lines(field.answer("conflicts"))) {
        auto w = rooted(words(line));

        if (w.size() > 4 && w[1] == "CONFLICT")
            w.erase(w.begin() + 3, w.begin() + 5);

        std::string joined;

        for (const auto& word : w)
            joined += word + " ";

        out.push_back(joined);
    }

    return out;
}

/// Each device's copy on the root: its mac, class, kind, records, whether broken, its values; not when it was heard.
std::vector<std::string> copies(Field& field) {
    std::vector<std::string> out;

    for (std::size_t i = 0;; ++i) {
        auto w = rooted(words(field.answer("device " + tet::detail::hex_number(i))));
        require(w.size() >= 4 && w[1] == "OK", "the root answers device");

        if (w.size() < 9)
            break;

        out.push_back(w[4] + " " + w[5] + " " + w[6] + " " + w[7] + " " + w[9] + " " + (w.size() > 10 ? w[10] : ""));
    }

    return out;
}

/// The shrine `i`'s class and its first field, from the root's views: what `correct` takes.
std::pair<std::string, std::string> shrine_field(Field& field) {
    for (std::size_t i = 0;; ++i) {
        const auto line = field.answer("device " + tet::detail::hex_number(i));
        const auto w = words(line);

        if (w.size() < 9)
            std::fprintf(stderr, "%s\n", line.c_str());

        require(w.size() >= 9, "a shrine has a copy");

        if (std::stoull(w[4], nullptr, 16) != mac(Pat))
            continue;

        const auto fields = words(field.answer("fields " + w[5]));
        require(fields.size() >= 7, "its fields are described");
        const auto first = fields[6].substr(0, fields[6].find('.'));
        return {w[5], first};
    }
}

struct Outcome {
    std::vector<std::string> conflicts, copies;
    std::int64_t hp = 0;
    std::string correction;
};

void print(const std::vector<std::string>& lines) {
    for (const auto& line : lines)
        std::fprintf(stderr, "  %s\n", line.c_str());
}

/// The play, on either root: conflicts, then a correction while paused.
Outcome play(Field& field) {
    field.with_root([&](auto& n, std::uint64_t local) { n.create_session(1, local); });
    field.pass(6000ms);
    field.with_root([&](auto& n, std::uint64_t local) { n.start(local); });
    field.pass(3000ms);
    conflict(field);

    Outcome out{.conflicts = conflicts(field), .copies = copies(field), .hp = field.hp()};
    require(out.conflicts.size() >= 3, "the play leaves conflicts to decide");

    require(field.answer("pause").starts_with("TET OK pause"), "the organizer pauses");
    field.pass(3000ms);
    const auto code = shrine_field(field).second;
    const auto made = field.answer("correct " + tet::detail::hex_number(mac(Pat), 12) + " 0x" + code + " 7");
    require(made.find("TET OK correct") != std::string::npos, "the organizer corrects a shrine");
    field.pass(5000ms);
    const auto listed = lines(field.answer("corrections"));
    require(listed.size() == 2 && listed[0].find("delivered") != std::string::npos, "the correction is delivered");
    out.correction = words(listed[0])[3];
    return out;
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 3, "usage: computer_root_schwi_tests <bayou-js-dir> <work-dir>");
    const auto game = read_package(argv[1], "raid-boss");
    const std::filesystem::path work = argv[2];

    via_gateway = false;
    Outcome alone;
    // A heal after the play, then a restart of the root: the conflicts before and after it.
    std::vector<std::string> alone_healed, alone_restarted;
    {
        Field field(game, work / "alone");
        alone = play(field);
        require(field.answer("start").starts_with("TET OK start"), "the organizer goes on");
        field.pass(3000ms);
        field.act(Pat, [](tet::test::Node& n, std::uint64_t local) { require(n.input("heal", local), "heal"); });
        field.pass(30'000ms);
        const auto kept = conflicts(field);
        field.act(Root, std::function<void(std::uint64_t)>([&](std::uint64_t) {
            auto& r = field.resident(Root);
            r.node.reset();
            r.node = std::make_unique<tet::test::Node>(
                tet::test::Node::Storage{.journal = &r.journal, .library = &r.library_files},
                mac(Root), "generic", "game", MeshNetwork::payload_bytes, true, [&r] { return r.random(); },
                tet::RootType::Full);
            r.network->serve(*r.node);
        }));
        field.pass(5000ms);
        alone_healed = kept;
        alone_restarted = conflicts(field);
        // An open conflict's merge preview (`fix`) is what the order holds: the same after a restart.
        if (alone_restarted != alone_healed) {
            print(alone_healed);
            print(alone_restarted);
            require(false, "a restarted root lists its conflicts as before, fix included");
        }
    }

    via_gateway = true;
    Field field(game, work / "computer");
    const auto hosted = play(field);

    if (hosted.conflicts != alone.conflicts || hosted.copies != alone.copies || hosted.hp != alone.hp ||
        hosted.correction != alone.correction) {
        std::fprintf(stderr, "root alone:\n");
        print(alone.conflicts);
        print(alone.copies);
        std::fprintf(stderr, "root on the computer:\n");
        print(hosted.conflicts);
        print(hosted.copies);
        require(false, "a root on the computer plays as one on its board");
    }

    require(field.answer("status").find(" computer=1 link=up ") != std::string::npos, "status says the radio is there");

    // Unplugged for a minute: the root says nothing and hears nothing, and a shrine heals meanwhile.
    require(field.answer("start").starts_with("TET OK start"), "the organizer goes on");
    field.pass(3000ms);
    const auto before = field.hp();
    field.unplug();
    field.pass(3000ms);
    require(!field.computer->linked(), "unplugged, the radio is lost");
    const auto status = field.answer("status");
    require(status.find(" link=down ") != std::string::npos && status.find("radio is unplugged") != std::string::npos,
            "status says so");
    field.act(Pat, [](tet::test::Node& n, std::uint64_t local) { require(n.input("heal", local), "heal"); });
    field.pass(60'000ms);
    require(field.hp() == before, "the root does not hear the heal");
    require(field.resident(Root).board->computer() == false, "the board knows the computer is gone");

    field.plug();
    field.pass(30'000ms);
    require(field.computer->linked(), "plugged in again, the radio is back");
    require(field.hp() == std::min<std::int64_t>(1000, before + 100), "and the root learns of the heal");

    // The computer restarts: its journal file gives back every copy and conflict.
    const auto kept = conflicts(field);
    const auto copied = copies(field);
    const auto hp = field.hp();
    field.computer.reset();
    field.start_computer();
    field.pass(5000ms);
    require(field.computer->linked(), "restarted, it finds its board");
    // As a root on its board, and as before the restart, fix included.
    if (kept != alone_healed || conflicts(field) != kept || conflicts(field) != alone_restarted || copies(field) != copied || field.hp() != hp) {
        std::fprintf(stderr, "hp %lld then %lld\n", static_cast<long long>(hp), static_cast<long long>(field.hp()));
        print(alone_healed);
        print(alone_restarted);
        print(kept);
        print(conflicts(field));
        print(copied);
        print(copies(field));
        require(false, "a restarted computer root is where a restarted root on its board is");
    }

    // A root whose radio was another board: this one is refused.
    field.computer.reset();
    field.folder = work / "other";
    std::filesystem::remove_all(field.folder);
    std::filesystem::create_directories(field.folder);
    std::ofstream(field.folder / "root") << "020000000099 generic\n";
    field.start_computer();
    field.pass(3000ms);
    require(!field.computer->linked(), "a board that is not the root's is not its radio");
    require(field.answer("status").find("Another board") != std::string::npos, "status says why");

    // A board that also plays: a shrine under the board's MAC, beside the root on the computer under the derived one.
    gateway_plays = true;
    Field played(game, work / "playing");
    played.with_root([&](auto& n, std::uint64_t local) { n.create_session(1, local); });
    played.pass(6000ms);
    played.with_root([&](auto& n, std::uint64_t local) { n.start(local); });
    played.pass(5000ms);
    require(played.answer("status").find(" plays=1 ") != std::string::npos, "status says the board plays");

    const auto joined = [&] {
        for (const auto& copy : copies(played))
            if (words(copy)[0] == tet::detail::hex_number(mac(Root), 12))
                return copy;

        return std::string();
    }();
    require(!joined.empty(), "the board's own device joined the root on the computer");

    played.with_root([&](auto& n, std::uint64_t local) {
        n.change(std::vector<tet::shared::Part>{{tet::shared::Operation::Add, 0, -500}}, local);
    });
    played.pass(3000ms);
    const auto wounded = played.hp();
    played.act(Root, [](tet::test::Node& n, std::uint64_t local) { require(n.input("heal", local), "heal"); });
    played.pass(3000ms);
    require(played.hp() == wounded + 100, "the board's shrine heals the boss on the root, over the line");

    // A shrine on the air heals too: the root hears it through the board's radio, as before.
    played.act(Pat, [](tet::test::Node& n, std::uint64_t local) { require(n.input("heal", local), "heal"); });
    played.pass(3000ms);
    require(played.hp() == wounded + 200, "and a shrine on the air");

    const auto& peers = played.node(AltarA).replicator()._peers;
    const auto root_peer = peers.find(gateway::root_identity(mac(Root)));
    const auto board_peer = peers.find(mac(Root));
    require(root_peer != peers.end() && root_peer->second.is_root && board_peer != peers.end() &&
                !board_peer->second.is_root,
            "on the air, the root and the board's device are two stations, of one radio");
    const auto& own_peers = played.node(Root).replicator()._peers;
    require(own_peers.contains(gateway::root_identity(mac(Root))) && own_peers.at(gateway::root_identity(mac(Root))).is_root,
            "the board's device knows its root, heard over the line");

    // Isolated, the board is out of everyone's reach, the root on the computer included: its shrine's heal reaches the
    // root neither over the air nor over the line. Back in reach, the root learns of it as of any device's.
    const auto healed = played.hp();
    played.resident(Root).isolated = true;
    played.act(Root, [](tet::test::Node& n, std::uint64_t local) { require(n.input("heal", local), "heal"); });
    played.pass(10'000ms);
    require(played.hp() == healed, "isolated, the board's shrine does not reach the root, over the line either");
    played.resident(Root).isolated = false;
    played.pass(30'000ms);
    require(played.hp() == std::min<std::int64_t>(1000, healed + 100), "back in reach, the root learns of the heal");

    std::printf("computer root: %zu conflicts and %zu copies as on its board; unplugged, replugged and restarted; "
                "its gateway plays: %s\n",
                hosted.conflicts.size() - 1, hosted.copies.size(), joined.c_str());
    return 0;
}
