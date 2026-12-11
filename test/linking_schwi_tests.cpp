// Classes linked to devices by hand (tet/docs/distribution.md#linking-by-hand), through the root's console over the
// Schwi radio, which loses a third of the frames: two devices that wait and are linked to different classes, a third
// that declares its own; one unlinked while it is off, relinks, a blink, places and nicknames, reboots of devices and
// root before and during the game, and a late device.
#include "bricks/tet/console_linking.hpp"
#include "bricks/tet/node.hpp"
#include "support/recording_hardware.hpp"
#include "support/runtime_packages.hpp"
#include "support/schwi_common.hpp"

#include <functional>
#include <iostream>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace bricks::tet::test;
namespace tet = bricks::tet;

enum : std::size_t { Root, One, Two, Own, Late, Count };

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
    bool off = false;       ///< It neither polls nor hears.
    std::string class_name; ///< What it declares at its next boot, as its flash keeps it.
    int blinks = 0;
    esp_partition_t journal{64 * 4096}, first{32 * 4096}, second{32 * 4096};
    std::mt19937_64 random;
    SchwiTransport transport;
    std::unique_ptr<Router> router;
    std::unique_ptr<tet::test::Node> node;

    explicit Resident(std::size_t i)
        : index(i), class_name(i == Root ? "boss" : i == Own ? "altar" : ""), skew(1000 + 333'333 * i), random(i),
          transport(SchwiAddress{.value = static_cast<std::uint8_t>(i + 1)}) {
        boot();
        transport.register_callback([this, lost = std::mt19937(static_cast<unsigned>(i))](Packet packet) mutable {
            if (lost() % 3 && !off)
                router->handle_packet(packet);
        });
    }

    /// Starts the node again on its storage, as after a power cut.
    void boot() {
        node.reset();
        router = std::make_unique<Router>(transport, Router::Config{.ttl = tet::fixed_flood_ttl});
        node = std::make_unique<tet::test::Node>(
            tet::test::Node::Storage{.journal = &journal, .first_library = &first, .second_library = &second},
            mac(index), "generic", class_name, Router::max_payload_size, index == Root,
            [this] { return random(); }, tet::RootType::Full);
        node->on_link = [this](const std::string& linked) { class_name = linked; };
        node->on_blink = [this] { ++blinks; };
        node->send = [this](const std::vector<std::uint8_t>& bytes, std::uint8_t ttl) {
            router->send(packet(bytes), ttl);
        };
        node->send_nearby = [this](const std::vector<std::uint8_t>& bytes) { router->send(packet(bytes), 0); };
        router->register_callback(
            [this](Packet received) { node->receive(mac(received.source.value - 1u), received.payload, local()); });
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

struct Field {
    schwi::Simulation sim{{.radio = {.rssi_from_distance = [](double distance) { return -30.0 - distance; },
                                     .reachability_threshold = -36.0,
                                     .delivery_delay = 2ms}}};
    std::vector<schwi::TypedDeviceHandle<State>> nodes;
    std::chrono::milliseconds now{0};
    std::uint64_t setup = 0;

    explicit Field(const std::vector<std::uint8_t>& package) {
        const auto type = sim.add_device_class(
            [index = std::size_t{0}]() mutable { return State{.resident = std::make_unique<Resident>(index++)}; },
            schwi::on<Act>([](schwi::Context& ctx, State& state, const Act& act) {
                bind(ctx, *state.resident);
                act.run(state.resident->local());
            }),
            schwi::on<schwi::PacketReceived>([](schwi::Context& ctx, State& state, const schwi::PacketReceived& event) {
                bind(ctx, *state.resident);
                state.resident->transport.handle_radio_receive(event.payload);
            }));
        const auto index = tet::decode_package_index(package);
        tet::Setup plan{.name = "raid-boss", .revision = 1, .game = index.name};

        for (const auto& key : index.keys)
            plan.info.push_back({.key = key.key, .value = 100});

        for (std::size_t i = 0; i < Count; ++i) {
            nodes.push_back(sim.add_device(type));
            place(i, 0);
            node(i).library().put(package);
        }

        place(Late, 5000);
        setup = node(Root).library().put(tet::encode(plan));
        act(Root, [this](tet::test::Node& n, std::uint64_t local) { n.create_session(setup, local); });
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

    /// Puts `i` in the group at `x`; groups far apart do not hear each other.
    void place(std::size_t i, double x) {
        sim.set_position(nodes[i], {.x = x + static_cast<double>(i), .y = 0.0});
    }

    void act(std::size_t i, std::function<void(tet::test::Node&, std::uint64_t)> action) {
        now += 5ms;
        sim.at(now, nodes[i], Act{.run = [this, i, action](std::uint64_t local) { action(node(i), local); }});
        sim.run_until(schwi::Simulation::TimePoint{now});
    }

    void pass(std::chrono::milliseconds duration) {
        for (const auto end = now + duration; now < end; now += 20ms) {
            for (std::size_t i = 0; i < Count; ++i)
                sim.at(now + 20ms, nodes[i], Act{.run = [this, i](std::uint64_t local) {
                    if (!resident(i).off)
                        node(i).poll(local);
                }});

            sim.run_until(schwi::Simulation::TimePoint{now + 20ms});
        }
    }

    /// A power cut: `i` starts again from its storage.
    void restart(std::size_t i) {
        act(i, [this, i](tet::test::Node&, std::uint64_t) {
            resident(i).booted = resident(i).now;
            resident(i).skew = 0;
            resident(i).boot();
        });
    }

    bool input(std::size_t i, const char* event) {
        bool applied = false;
        act(i, [&](tet::test::Node& n, std::uint64_t local) { applied = n.input(event, local); });
        return applied;
    }

    /// What the root's console answers; a refusal's reason after "ERROR ".
    std::string console(const std::string& line) {
        std::string out;
        act(Root, [&](tet::test::Node& n, std::uint64_t local) {
            try {
                out = tet::linking_command(n, line, local).value_or("none");
            } catch (const std::runtime_error& error) {
                out = std::string("ERROR ") + error.what();
            }
        });
        return out;
    }

    /// The state and class of `i` in the root's list, as "joined altar", or empty if it is not listed.
    std::string listed(std::size_t i) {
        for (int at = 0;; ++at) {
            std::istringstream words(console("devices " + tet::detail::hex_number(static_cast<std::uint64_t>(at))));
            std::string skip, id, state, class_name;
            words >> skip >> skip >> skip >> skip >> skip >> skip >> id >> state >> class_name;

            if (id == "0")
                return {};

            if (id == text(i))
                return state + " " + class_name;
        }
    }

    static std::string text(std::size_t i) {
        return tet::detail::hex_number(mac(i), 12);
    }

    /// Passes time until `i` is listed so, for at most two minutes.
    bool becomes(std::size_t i, const std::string& expected) {
        for (int tries = 0; tries < 120; ++tries) {
            if (listed(i) == expected)
                return true;

            pass(1000ms);
        }

        std::cerr << i << " is listed as '" << listed(i) << "', not '" << expected << "'\n";
        return false;
    }

    /// Passes time until `i` plays its class: the button of that class works.
    bool plays(std::size_t i, const char* event) {
        for (int tries = 0; tries < 60; ++tries) {
            if (input(i, event))
                return true;

            pass(1000ms);
        }

        return false;
    }

    std::uint64_t run() {
        return node(Root).device().state().run;
    }

    void start() {
        act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
    }
};

/// Two devices without a class wait and are linked to different ones; the session stays.
void linked(Field& field) {
    require(field.becomes(One, "waiting -") && field.becomes(Two, "waiting -"), "devices without a class wait");
    require(field.becomes(Own, "joined altar") && field.listed(Late).empty(), "one with a class of its own joins");
    require(field.console("devices 63").ends_with(" 0 0"), "past the list's end, before the start");
    require(field.console("classes") == "TET OK classes - altar,shrine" &&
                field.console("classes generic") == "TET OK classes generic altar,shrine" &&
                field.console("classes door") == "TET OK classes door -",
            "the classes to choose from");

    require(field.console("link boss " + field.text(One)) == "ERROR class boss cannot be linked" &&
                field.console("link altar " + field.text(Late)) == "ERROR device 020000000004 is not known" &&
                field.console("link altar " + field.text(Root)) == "ERROR the root has its own class" &&
                field.console("link altar box").starts_with("ERROR not a hexadecimal number"),
            "refused");

    const auto run = field.run();
    require(field.console("link altar " + field.text(One)) == "TET OK link 0" &&
                field.console("link shrine " + field.text(Two)) == "TET OK link 0" &&
                field.listed(Two) == "linked shrine",
            "linked, without a new session");
    require(field.becomes(One, "joined altar") && field.becomes(Two, "joined shrine") && field.run() == run,
            "and they join the same run");
    require(field.resident(One).class_name == "altar" && field.resident(Two).class_name == "shrine",
            "each keeps its class");

    require(field.console("blink " + field.text(One)) == "TET OK blink 1", "a blink");
    field.pass(10'000ms);
    require(field.resident(One).blinks > 0 && field.resident(Two).blinks == 0 && field.run() == run,
            "only the one asked blinks");
}

/// Places and nicknames, in a revision uploaded beside the running session; no device minds.
void placed(Field& field) {
    auto& library = field.node(Root).library();
    auto setup = tet::decode_setup(library.read(field.node(Root).current_setup_id()));
    const auto session = field.node(Root).device().state().session;
    ++setup.revision;
    setup.devices.push_back({.id = mac(Own),
                             .place = tet::Setup::Place{.map = "home", .x = 2500, .y = 10'000},
                             .nickname = "Br\xc3\xa1na"});
    const auto id = library.put(tet::encode(setup));
    const auto line = field.console("devices 3");
    require(line.starts_with("TET OK devices 4 " + tet::detail::hex_number(id, 16) + " 0 020000000003 joined altar "),
            ("the device's line: " + line).c_str());
    require(line.find(" generic ") != std::string::npos && line.ends_with(" - 686f6d65 9c4 2710 4272c3a16e61"),
            ("with its place and nickname: " + line).c_str());
    require(field.node(Root).device().state().session == session, "in the same session");
}

/// Before the start a joined device's class is undone or changed by a new session of a new revision, in one step.
void changed(Field& field) {
    field.resident(One).off = true;
    const auto run = field.run();
    const auto answer = field.console("unlink " + field.text(One));
    require(answer == "TET OK unlink " + tet::detail::hex_number(field.node(Root).device().state().session) &&
                field.run() != run,
            "unlinking a joined device makes a new session");
    require(field.becomes(Two, "joined shrine") && field.becomes(Own, "joined altar") &&
                field.listed(One) == "known -",
            "the others join it, the one that is off does not");

    field.resident(One).off = false;
    require(field.becomes(One, "waiting -") && field.resident(One).class_name.empty(),
            "once it is on again it learns that it has no class, and waits");
    field.restart(One);
    field.pass(5000ms);
    require(field.node(One).status() == tet::test::Node::Status::Unassigned, "also after a reboot");

    const auto second = field.run();
    require(field.console("link shrine " + field.text(One)) == "TET OK link 0", "linked again");
    require(field.becomes(One, "joined shrine") && field.run() == second, "and joins the run");

    // Both change in one command and one new session.
    field.console("link altar " + field.text(One) + " " + field.text(Two));
    require(field.run() == second + 1 && field.becomes(One, "joined altar") && field.becomes(Two, "joined altar"),
            "two relinked together");

    // The self-declared one may be given another class as well.
    field.console("link shrine " + field.text(Two) + " " + field.text(Own));
    require(field.becomes(One, "joined altar") && field.becomes(Two, "joined shrine") &&
                field.becomes(Own, "joined shrine") && field.resident(Own).class_name == "shrine",
            "relinked once more");

    const auto third = field.run();
    require(field.console("link shrine " + field.text(Two)) == "TET OK link 0" && field.run() == third,
            "the class it has already changes nothing");
}

/// Reboots of a device and the root, before and during the game; after the start only a new device is linked.
void played(Field& field) {
    field.restart(Root);
    field.restart(Two);
    field.pass(10'000ms);
    require(field.listed(Two) == "joined shrine", "a reboot of device and root keeps the class");

    field.start();
    field.pass(3000ms);
    require(field.plays(One, "hit") && !field.input(One, "heal") && field.plays(Two, "heal") &&
                field.plays(Own, "heal"),
            "each plays the class linked to it");

    const auto run = field.run();
    require(field.console("link shrine " + field.text(One)) ==
                    "ERROR device 020000000001 plays already: the game has started" &&
                field.console("unlink " + field.text(Two)).starts_with("ERROR device 020000000002 plays already"),
            "no change after the start");

    field.place(Late, 0);
    require(field.becomes(Late, "waiting -"), "a late device waits");
    require(field.console("link altar " + field.text(Two) + " " + field.text(Late)).starts_with("ERROR device"),
            "all or none");
    require(field.listed(Late) == "waiting -", "so the late one still waits");
    require(field.console("link altar " + field.text(Late)) == "TET OK link 0" &&
                field.becomes(Late, "joined altar") && field.plays(Late, "hit") && field.run() == run,
            "and plays once it is linked");

    field.restart(One);
    field.restart(Late);
    field.restart(Root);
    field.pass(5000ms);
    field.start();
    require(field.plays(One, "hit") && field.plays(Late, "hit") && field.run() == run, "after reboots too");
}

/// A root that restarts forgets who waits; a device linked but not told yet learns its class all the same.
void told_later(Field& field) {
    require(field.becomes(One, "waiting -"), "a device waits");
    field.resident(One).off = true;
    field.console("link altar " + field.text(One));
    field.restart(Root);
    field.pass(30'000ms);
    require(field.listed(One) == "linked altar", "it is off when it is linked, and the root restarts");
    field.resident(One).off = false;
    require(field.becomes(One, "joined altar"), "it joins when it is on again");
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: linking_schwi_tests <raid-boss package>");
    std::ifstream in(argv[1], std::ios::binary);
    const std::vector<std::uint8_t> package{std::istreambuf_iterator<char>(in), {}};

    {
        Field field(package);
        linked(field);
        placed(field);
        changed(field);
        played(field);
    }

    Field field(package);
    told_later(field);
    std::cout << "linking by hand Schwi tests passed\n";
}
