// Boards on a table, simulated: real `tet::Node`s over Schwi's radio, each behind the console its firmware has
// (docs/console.md), with its own journals, library and NVS, which outlive a reset as on the board. For the dry run of the
// run on boards (devices/README.md#from-the-browser). What only hardware has is left out: pins, screens, heap, a gateway.
#include "bricks/tet/journal_sizes.hpp"
#include "bricks/tet/node.hpp"
#include "bricks/tet/root_role.hpp"
#include "computer/root_console.hpp"
#include "support/recording_hardware.hpp"
#include "support/schwi_common.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
namespace tet = bricks::tet;
namespace schwi = bricks::schwi;
using Node = tet::test::Node;
using tet::test::MeshNetwork;

/// `esp_reset_reason_t`: switched on, restarted by its program, by its USB.
enum Reset { PowerOn = 1, Software = 3, Usb = 11 };

struct Act {
    std::function<void()> run;
};

struct Board {
    /// What is lost at a reset.
    struct Powered {
        std::unique_ptr<MeshNetwork> network;
        std::unique_ptr<Node> node;
        std::unique_ptr<tet::RootRole> role;
        std::unique_ptr<tet::computer::RootConsole<Node>> console;
        std::optional<std::string> shown, warning;
        std::optional<tet::Error> error;
        bool isolated = false, becoming_root = false;
        std::set<std::uint64_t> hears;
    };

    std::string type; ///< Of the firmware on it; empty: nothing that boots.
    std::uint64_t mac = 0;
    std::size_t index = 0;
    std::uint64_t now = 0, booted = 0;
    // Its flash.
    std::unique_ptr<esp_partition_t> journal, root_journal;
    std::unique_ptr<tet::MemoryFileStore> library;
    std::string class_name, linked, identifier;
    tet::Marker marker;
    tet::RootSetting setting = tet::RootSetting::Device;
    std::unique_ptr<Powered> powered;
    std::optional<schwi::Context> context;
    std::mt19937_64 random;
    std::string out; ///< What it printed and nobody took yet.

    std::uint64_t local() const {
        return now - booted;
    }

    void print(const std::string& line) {
        out += line + "\n";
    }

    void erase() {
        const auto* sizes = tet::journal_sizes::board(type);
        journal = std::make_unique<esp_partition_t>(sizes ? sizes->_device : 0x90000);
        root_journal = std::make_unique<esp_partition_t>(sizes ? sizes->_root : 0xD0000);
        library = std::make_unique<tet::MemoryFileStore>((type == "s3-root" ? 512 : 128) * 4096);
    }

    void erase_all() {
        erase();
        class_name = linked = identifier = "";
        marker = {};
        setting = tet::RootSetting::Device;
    }

    bool is_root() const {
        return powered->role->is_root();
    }

    /// A node for its role, as the firmware makes one at boot and as it becomes the root.
    void make_node() {
        auto& on = *powered;
        on.node.reset();
        on.node = std::make_unique<Node>(
            Node::Storage{.journal = is_root() ? root_journal.get() : journal.get(), .library = library.get()}, mac, type,
            class_name, MeshNetwork::payload_bytes, is_root(), [this] { return random(); },
            type == "s3-root" ? tet::RootType::Full : tet::RootType::Partial);
        auto& node = *on.node;
        node.hardware()._device_type = type;
        node.hardware().set("battery", 100);
        node.send = [this](const bricks::disnet::mesh::SendOptions& options, std::span<const std::uint8_t> payload) {
            return powered->isolated ? bricks::disnet::mesh::SendResult::Queued : powered->network->send(options, payload);
        };
        node.writable = [this](std::uint8_t priority) { return powered->network->writable(priority); };
        node.air = [this] { return powered->network->air_heard(); };
        on.network->receive = [this](const bricks::disnet::mesh::Received& message) { powered->node->receive(message); };
        node.set_stored_class(linked);
        node.set_marker(marker);

        if (!identifier.empty())
            node.set_identifier(identifier);

        node.on_link = [this](const std::string& name) { linked = name; };
        node.on_blink = [this] { print("TET BLINK"); };
        on.shown.reset();
    }

    void boot(int reset) {
        powered.reset();
        booted = now;

        if (type.empty())
            return;

        powered = std::make_unique<Powered>();
        powered->network = std::make_unique<MeshNetwork>(mac, [this] { return local(); });

        if (context)
            powered->network->bind(*context);

        powered->role = std::make_unique<tet::RootRole>(setting, 0);

        if (setting == tet::RootSetting::Made)
            setting = tet::RootSetting::Root;

        powered->console = std::make_unique<tet::computer::RootConsole<Node>>(
            [this](auto run) { run(*powered->node, local()); });
        make_node();
        char line[128];
        std::snprintf(line, sizeof line, "TET READY %012llx root=%d reset=%d radio=2%s", static_cast<unsigned long long>(mac),
                      is_root(), reset, type == "s3-root" ? " psram=8388608" : "");
        print(line);
    }

    /// A pass of the firmware's loop.
    void poll() {
        if (!powered)
            return;

        auto& on = *powered;
        on.node->poll(local());
        on.node->tick(local());
        const auto since = on.role->listening_since();
        const auto change = on.role->poll(local(), local(), since && on.node->heard_root(*since), false,
                                          std::exchange(on.becoming_root, false));

        if (change == tet::RootRole::Change::Root) {
            if (setting != tet::RootSetting::Root)
                Node::clear_root_journal(root_journal.get());

            setting = tet::RootSetting::Root;
            make_node();
            print("TET ROLE root=1");
        } else if (change == tet::RootRole::Change::Device) {
            setting = tet::RootSetting::Device;
            print("TET ROLE root=0");
        }

        const auto& hardware = on.node->hardware();
        const auto shown = hardware._shown.value_or("null");

        if (on.shown != shown) {
            on.shown = shown;

            if (type != "rg_box")
                print("TET OUTPUT " + std::to_string(local()) + " " + shown);
        }

        if (on.error != hardware._error) {
            on.error = hardware._error;

            if (on.error)
                print("TET ERROR " + std::string(tet::name(*on.error)));
        }

        if (on.warning.value_or("") != hardware._warning)
            print("TET WARNING " + hardware._warning);

        on.warning = hardware._warning;
    }

    std::string status() const {
        auto& node = *powered->node;
        const auto& device = node.device();
        const auto& state = device.state();
        char text[640];
        std::snprintf(text, sizeof text,
                      "TET STATUS mac=%012llx root=%d capability=%s format=%u seq=%llu session=%08llx setup=%04x game=%016llx "
                      "timeline=%u/%uB running=%d started=%d provisioning=%d clock=%d time=%llu items=%u received=0 "
                      "overflowed=0 error=%s ttl=4 radio=2 hear=%s loss=0 sent= heap=183540 minheap=98000 block=90112 "
                      "stack=9000 loop_us=16000 uptime=%llu reset=1 failures=0 dropped=0 ",
                      static_cast<unsigned long long>(mac), is_root(), type == "s3-root" ? "full" : "partial",
                      static_cast<unsigned>(tet::format_version), static_cast<unsigned long long>(state.seq),
                      static_cast<unsigned long long>(state.session), static_cast<unsigned>(state.setup),
                      static_cast<unsigned long long>(state.game), static_cast<unsigned>(state.timeline._entries.size()),
                      static_cast<unsigned>(state.timeline.bytes()), device.timeline_running(),
                      state.timeline.boundaries() != 0, device.provisioning(), device.clock()._synchronized ? 1 : 0,
                      static_cast<unsigned long long>(device.clock().now(local())),
                      static_cast<unsigned>(node.library().items().size()),
                      node.error() ? std::string(tet::name(*node.error())).c_str() : "none",
                      powered->isolated ? "none" : powered->hears.empty() ? "all" : "some",
                      static_cast<unsigned long long>(local()));
        return text + ("problem=\"" + node.problem() + "\" warning=\"" + node.warning() + "\"");
    }

    void say(const std::string& line) {
        if (!powered)
            return;

        auto& on = *powered;
        tet::Words in(line);
        std::string verb, word, more;
        in >> verb;
        const auto ok = [&](const std::string& result = "0") { print("TET OK " + verb + " " + result); };

        if (verb.empty())
            return;

        if (verb == "status") {
            print(status());
        } else if (verb == "state") {
            print("TET STATE " + on.node->state_text());
        } else if (verb == "restart" || verb == "wipe") {
            if (verb == "wipe")
                erase();

            print("TET RESTARTING");
            boot(Software);
        } else if (verb == "root") {
            in >> word >> more;

            if (word == "1" && more == "now")
                on.becoming_root = !is_root();
            else if (word == "0")
                setting = tet::RootSetting::Device;
            else if (!is_root() && setting != tet::RootSetting::Root) {
                Node::clear_root_journal(root_journal.get());
                setting = tet::RootSetting::Made;
            }

            if (on.becoming_root)
                poll();

            ok(word);
        } else if (verb == "class") {
            in >> word;
            class_name = word;
            linked = "";
            ok();
        } else if (verb == "marker") {
            if (in >> word) {
                in >> more;
                marker = {.colour = static_cast<std::uint8_t>(std::stoul(word)),
                          .marking = static_cast<std::uint16_t>(std::stoul(more))};
                on.node->set_marker(marker);
            }

            print("TET MARKER " + std::to_string(marker.colour) + " " + std::to_string(marker.marking));
            ok();
        } else if (verb == "identifier" && type == "rg_box") {
            if (in >> word) {
                identifier = word == "off" ? "" : word;
                on.node->set_identifier(identifier);
            }

            print("TET IDENTIFIER " + identifier);
            ok();
        } else if (verb == "isolate") {
            in >> word;
            on.isolated = word != "0";
            ok();
        } else if (verb == "hear") {
            on.hears.clear();

            while (in >> word)
                on.hears.insert(std::stoull(word, nullptr, 16));

            ok();
        } else if (verb == "in") {
            in >> word;
            ok(on.node->input(word, local()) ? "1" : "0");
        } else if (verb == "failures") {
            ok();
        } else if (verb == "peers") {
            for (const auto& [from, peer] : on.node->replicator()._peers) {
                char text[96];
                std::snprintf(text, sizeof text, "TET PEER %012llx %s root=%d %llu ms ago", static_cast<unsigned long long>(from),
                              peer.device_type.c_str(), peer.is_root, static_cast<unsigned long long>(local() - peer.heard_ms));
                print(text);
            }

            ok(tet::detail::hex_number(on.node->replicator()._peers.size()));
        } else {
            // What the root's console answers is the same code on a board and on a computer.
            print(on.console->answer(*on.node, mac, local(), line));
        }
    }
};

struct State {
    Board* board;
};

/// All on one table, half a metre from its middle: everyone hears everyone well, as on a bench at low power.
struct Table {
    schwi::Simulation sim{{.radio = {.rssi_from_distance = [](double distance) { return -30.0 - 8 * distance; },
                                     .reachability_threshold = -90.0,
                                     .delivery_delay = std::chrono::milliseconds{2}},
                           .record = schwi::Config::Record::Off}};
    std::vector<std::unique_ptr<Board>> boards;
    std::vector<schwi::TypedDeviceHandle<State>> devices;
    std::uint64_t now = 1000;

    void bind(schwi::Context& context, Board& board) {
        board.now = std::chrono::duration_cast<std::chrono::milliseconds>(context.now().time_since_epoch()).count();
        board.context.emplace(context);

        if (board.powered)
            board.powered->network->bind(context);
    }

    std::size_t add(std::uint64_t mac) {
        const auto index = boards.size();
        auto& board = *boards.emplace_back(std::make_unique<Board>());
        board.mac = mac;
        board.index = index;
        board.random.seed(mac);
        board.erase_all();
        const auto type = sim.add_device_class(
            [raw = &board] { return State{raw}; },
            schwi::on<Act>([this](schwi::Context& context, State& state, const Act& act) {
                bind(context, *state.board);
                act.run();
            }),
            schwi::on<schwi::PacketReceived>([this](schwi::Context& context, State& state, const schwi::PacketReceived& packet) {
                auto& to = *state.board;
                bind(context, to);
                const auto from = boards.at(packet.source.value)->mac;

                if (!to.powered || to.powered->isolated || (!to.powered->hears.empty() && !to.powered->hears.contains(from)))
                    return;

                to.powered->network->heard(from, packet.payload,
                                           static_cast<std::int8_t>(std::clamp(std::lround(packet.rssi), -128l, 127l)));
            }));
        devices.push_back(sim.add_device(type));
        sim.set_position(devices.back(), {.x = .5 * std::cos(static_cast<double>(index)), .y = .5 * std::sin(static_cast<double>(index))});
        return index;
    }

    /// Runs `run` on board `i` now, in the simulation's time; what it throws does not pass through the simulation.
    void act(std::size_t i, std::function<void(Board&)> run) {
        std::string refused;
        ++now;
        sim.at(schwi::Simulation::TimePoint{std::chrono::milliseconds{now}}.time_since_epoch(), devices.at(i), Act{[&, i] {
                   try {
                       run(*boards[i]);
                   } catch (const std::exception& error) {
                       refused = error.what();
                   }
               }});
        sim.run_until(schwi::Simulation::TimePoint{std::chrono::milliseconds{now}});

        if (!refused.empty())
            boards[i]->print("TET ERROR simulated: " + refused);
    }

    void run(std::uint64_t ms) {
        // A pass of every board each 20 ms, as their firmware's loops.
        for (const auto end = now + ms; now < end;) {
            const auto next = now + 20;

            for (std::size_t i = 0; i < boards.size(); ++i)
                act(i, [](Board& board) { board.poll(); });

            now = std::max(now, next);
            sim.run_until(schwi::Simulation::TimePoint{std::chrono::milliseconds{now}});
        }
    }
};

Table& table() {
    static Table it;
    return it;
}

std::string answer;

const char* took(std::string text) {
    answer = std::move(text);
    return answer.c_str();
}
} // namespace

extern "C" {
/// A board with this MAC and nothing on its flash that boots: its number.
int boards_add(const char* mac) {
    return static_cast<int>(table().add(std::stoull(mac, nullptr, 16)));
}

/// Firmware of `type` written onto board `i`, "" for none; `erase`: the rest of its flash is blank.
void boards_flash(int i, const char* type, int erase) {
    table().act(i, [&](Board& board) {
        const bool other = board.type != type;
        board.powered.reset();
        board.type = type;

        if (erase || other)
            board.erase_all();

        board.boot(PowerOn);
    });
}

/// Types a line at board `i`'s console.
void boards_say(int i, const char* line) {
    table().act(i, [&](Board& board) { board.say(line); });
}

/// Takes board `i`'s power, gives it back, or resets it by its USB (2).
void boards_power(int i, int on) {
    table().act(i, [&](Board& board) {
        if (on)
            board.boot(on == 2 ? Usb : PowerOn);
        else
            board.powered.reset();
    });
}

/// Lets `ms` pass: what the boards printed since the last call, each line after its board's number and a space.
const char* boards_run(int ms) {
    table().run(static_cast<std::uint64_t>(ms));
    std::string out;

    for (auto& board : table().boards) {
        std::size_t at = 0;

        for (std::size_t end; (end = board->out.find('\n', at)) != std::string::npos; at = end + 1)
            out += std::to_string(board->index) + " " + board->out.substr(at, end - at) + "\n";

        board->out.clear();
    }

    return took(out);
}

/// What the last calls of board `i`'s render drew, one a line.
const char* boards_lit(int i) {
    std::string out;

    if (const auto& board = *table().boards.at(i); board.powered)
        for (const auto& call : board.powered->node->hardware()._told)
            out += call + "\n";

    return took(out);
}
}
