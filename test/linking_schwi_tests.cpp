// Classes linked to devices by hand (docs/sessions.md), through the root's console over the
// Schwi radio, which loses a third of the frames: two devices that wait and are linked to different classes, a third
// that declares its own; one unlinked while it is off, relinks, a blink, places and nicknames, reboots of devices and
// root before and during the game, and a late device.
#include "bricks/tet/console_linking.hpp"
#include "bricks/tet/console_params.hpp"
#include "bricks/tet/node.hpp"
#include "support/recording_hardware.hpp"
#include "support/runtime_packages.hpp"
#include "support/schwi_common.hpp"

#include <cstdlib>
#include <functional>
#include <map>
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

/// The kind of root, and the device type of every device, of the next Field.
tet::RootType root_type = tet::RootType::Full;
const char* device_type = "generic";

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
    bool off = false;  ///< It neither polls nor hears.
    bool deaf = false; ///< It polls but does not hear.
    bool no_joins = false; ///< It does not hear joins.
    bool no_poll = false;  ///< It hears but does not poll.
    bool no_answers = false; ///< It does not hear the root's answers to joins.
    bool unstored = false; ///< Its flash does not keep a class linked to it: the power goes before.
    std::string class_name; ///< What it declares.
    std::string linked;     ///< The class linked to it, as its flash keeps it.
    int blinks = 0;
    esp_partition_t journal{64 * 4096};
    bricks::tet::MemoryFileStore library_files{64 * 4096};
    std::mt19937_64 random;
    std::mt19937 lost;
    std::unique_ptr<MeshNetwork> network;
    std::unique_ptr<tet::test::Node> node;

    explicit Resident(std::size_t i)
        : index(i), class_name(i == Root  ? "game"
                               : i == Own ? "altar"
                                          : ""),
          skew(1000 + 333'333 * i), random(i), lost(static_cast<unsigned>(i)) {
        boot();
    }

    /// Starts the node again on its storage, as after a power cut.
    void boot() {
        node.reset();
        network = std::make_unique<MeshNetwork>(mac(index), [this] { return local(); });
        node = std::make_unique<tet::test::Node>(
            tet::test::Node::Storage{.journal = &journal, .library = &library_files},
            mac(index), device_type, class_name, MeshNetwork::payload_bytes, index == Root, [this] { return random(); },
            root_type);
        node->set_stored_class(linked);
        node->on_link = [this](const std::string& given) {
            if (!unstored)
                linked = given;
        };
        node->on_blink = [this] { ++blinks; };
        network->serve(*node);
        network->receive = [this](const bricks::disnet::mesh::Received& message) {
            if (no_joins && !message.payload.empty() && message.payload[0] == tet::JoinFrame::tag)
                return;

            if (const auto link = tet::LinkFrame::read(message.payload);
                no_answers && link && link->what == tet::LinkFrame::What::Joined)
                return;

            node->receive(message);
        };
    }

    /// Whether it hears the next frame: a third are lost.
    bool hears() {
        return lost() % 3 && !off && !deaf;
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
    std::uint16_t setup = 1;

    explicit Field(const std::vector<std::uint8_t>& package) {
        const auto type = sim.add_device_class(
            [index = std::size_t{0}]() mutable { return State{.resident = std::make_unique<Resident>(index++)}; },
            schwi::on<Act>([](schwi::Context& ctx, State& state, const Act& act) {
                bind(ctx, *state.resident);
                act.run(state.resident->local());
            }),
            schwi::on<schwi::PacketReceived>([](schwi::Context& ctx, State& state, const schwi::PacketReceived& event) {
                bind(ctx, *state.resident);
                if (state.resident->hears())
                    state.resident->network->heard(mac(event.source.value), event.payload);
            }));
        const auto index = tet::decode_package_index(package);
        tet::Setup plan{.number = 1, .name = "raid-boss", .game = index.name};

        for (const auto& key : index.keys) {
            if (key.source == tet::PackageIndex::KeySource::Game)
                plan.info.push_back({.key = key.key, .value = 100});
        }

        for (std::size_t i = 0; i < Count; ++i) {
            nodes.push_back(sim.add_device(type));
            place(i, 0);
            node(i).library().put(package);
        }

        place(Late, 5000);
        node(Root).library().put(tet::encode(plan));
        act(Root, [this](tet::test::Node& n, std::uint64_t local) { n.create_session(setup, local); });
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
                    if (!resident(i).off && !resident(i).no_poll)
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
                const auto linking = tet::linking_command(n, line, local);
                out = linking ? *linking : tet::params_command(n, line, local).value_or("none");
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

    /// Whether `i` shows these hit points of the boss.
    bool shows(std::size_t i, const std::string& points) {
        std::string shown;
        act(i, [&](tet::test::Node& n, std::uint64_t local) {
            n.tick(local);
            shown = n.hardware()._shown.value_or("nothing");
        });

        const auto same = shown == points || shown.starts_with(points + " ");

        if (!same)
            std::cerr << i << " shows '" << shown << "', not '" << points << "'\n";

        return same;
    }

    std::uint64_t session() {
        return node(Root).device().state().session;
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

    const auto session = field.session();
    require(field.console("link altar " + field.text(One)) == "TET OK link 1" &&
                field.console("link shrine " + field.text(Two)) == "TET OK link 1" &&
                field.listed(Two) == "linked shrine",
            "linked, without a new session");
    require(field.becomes(One, "joined altar") && field.becomes(Two, "joined shrine") && field.session() == session,
            "and they join the same session");
    require(field.resident(One).linked == "altar" && field.resident(Two).linked == "shrine",
            "each keeps its class");

    require(field.console("blink " + field.text(One)) == "TET OK blink 1", "a blink");
    field.pass(10'000ms);
    require(field.resident(One).blinks > 0 && field.resident(Two).blinks == 0 && field.session() == session,
            "only the one asked blinks");
}

/// Places and nicknames, in the root's notes of the setup; no device minds.
void placed(Field& field) {
    auto& library = field.node(Root).library();
    const auto session = field.node(Root).device().state().session;
    auto notes = tet::decode_notes(library.read(tet::notes_id(field.setup)));
    auto& own = notes.at(mac(Own));
    own.place = tet::Notes::Place{.map = "home", .x = 2500, .y = 10'000};
    own.nickname = "Br\xc3\xa1na";
    library.put(tet::encode(notes));
    const auto line = field.console("devices 3");
    require(line.starts_with("TET OK devices 4 0001 0 020000000003 joined altar "),
            ("the device's line: " + line).c_str());
    require(line.find(" generic ") != std::string::npos && line.ends_with(" - 686f6d65 9c4 2710 4272c3a16e61 - - - - - 0 0"),
            ("with its place and nickname: " + line).c_str());
    require(field.node(Root).device().state().session == session, "in the same session");
}

/// A joined device's class is undone or changed in the same session, once it is in the root's reach.
void changed(Field& field) {
    field.resident(One).off = true;
    const auto session = field.session();
    require(field.console("unlink " + field.text(One)) == "TET OK unlink 1" && field.session() == session,
            "unlinking a joined device keeps the session");
    require(field.listed(Two) == "joined shrine" && field.listed(Own) == "joined altar" &&
                field.listed(One) == "joined altar",
            "the others play on; the one that is off has not heard yet");

    field.resident(One).off = false;
    field.console("unlink " + field.text(One));
    require(field.becomes(One, "waiting -") && field.resident(One).linked.empty(),
            "once it is on again and told, it has no class, and waits");
    field.restart(One);
    field.pass(5000ms);
    require(field.node(One).status() == tet::test::Node::Status::Unassigned, "also after a reboot");

    require(field.console("link shrine " + field.text(One)) == "TET OK link 1", "linked again");
    require(field.becomes(One, "joined shrine") && field.session() == session, "and joins the session");

    // Both change in one command.
    field.console("link altar " + field.text(One) + " " + field.text(Two));
    require(field.session() == session && field.becomes(One, "joined altar") && field.becomes(Two, "joined altar"),
            "two relinked together");

    // The self-declared one may be given another class as well.
    field.console("link shrine " + field.text(Two) + " " + field.text(Own));
    require(field.becomes(One, "joined altar") && field.becomes(Two, "joined shrine") &&
                field.becomes(Own, "joined shrine") && field.resident(Own).linked == "shrine" && field.resident(Own).class_name == "altar",
            "relinked once more");
    require(field.session() == session, "all in one session");
}

/// Reboots of a device and the root, before and during the game; a class also changes after the start, and the device
/// starts it over.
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

    const auto session = field.session();
    require(field.console("link shrine " + field.text(One)) == "TET OK link 1" && field.becomes(One, "joined shrine") &&
                field.plays(One, "heal") && field.session() == session,
            "a change after the start: it plays its new class");
    require(field.console("link altar " + field.text(One)) == "TET OK link 1" && field.becomes(One, "joined altar") &&
                field.plays(One, "hit"),
            "and back");

    field.place(Late, 0);
    require(field.becomes(Late, "waiting -"), "a late device waits");
    require(field.console("link altar " + field.text(Late)) == "TET OK link 1" &&
                field.becomes(Late, "joined altar") && field.plays(Late, "hit") && field.session() == session,
            "and plays once it is linked");

    field.restart(One);
    field.restart(Late);
    field.restart(Root);
    field.pass(5000ms);
    field.start();
    require(field.plays(One, "hit") && field.plays(Late, "hit") && field.session() == session, "after reboots too");
}

/// Until the root has every record of `i` and its view is `i`'s state, as the class `i` plays now.
bool agrees(Field& field, std::size_t i) {
    const auto settled = [&] {
        const auto* own = field.node(i).partial();
        const auto* root = field.node(Root).partial();
        const auto* view = own && root && root->views() ? root->views()->device(mac(i)) : nullptr;
        return view && view->class_index == own->class_index() && view->admitted == own->records().made() &&
               view->view->actual() == own->local()->state() && view->broken.empty();
    };

    // Behind shared values a device's records wait to fill a frame, or for its sign of life.
    for (int waited = 0; waited < 600 && !settled(); ++waited)
        field.pass(1000ms);

    return settled();
}

/// Relinked before the first start, there and back, while another is unlinked and linked again: the root keeps a view
/// of each, and the records of both reach it.
void relinked_in_lobby(Field& field) {
    require(field.becomes(One, "waiting -") && field.becomes(Two, "waiting -"), "devices wait");
    field.console("link altar " + field.text(One) + " " + field.text(Two));
    require(field.becomes(One, "joined altar") && field.becomes(Two, "joined altar"), "both linked");

    require(field.console("param hit 60") == "TET OK param hit 60", "a param before the start");
    field.console("link shrine " + field.text(Two));
    for (int i = 0; i < 1000 && field.resident(Two).linked != "shrine"; ++i)
        field.pass(20ms);
    field.pass(700ms);
    field.console("link altar " + field.text(Two));
    field.pass(500ms);
    field.console("unlink " + field.text(One));
    require(field.becomes(One, "waiting -"), "unlinked");
    field.console("link altar " + field.text(One));
    require(field.becomes(One, "joined altar") && field.becomes(Two, "joined altar"), "both altar again");

    field.start();
    field.pass(3000ms);
    require(field.plays(One, "hit") && field.plays(Two, "hit"), "both play");
    require(agrees(field, One), "the root has a view of the one unlinked and linked again");
    require(agrees(field, Two), "and of the one relinked there and back");
}

/// Unlinked in the game and linked to its old class again: it starts that class over, the root admits it anew, and
/// its records reach the new view.
void unlinked_and_back(Field& field) {
    require(field.becomes(One, "waiting -"), "a device waits");
    field.console("link altar " + field.text(One));
    require(field.becomes(One, "joined altar"), "linked");
    field.start();
    field.pass(3000ms);
    require(field.plays(One, "hit") && field.plays(One, "hit") && agrees(field, One), "it plays altar");
    const auto owner = field.node(Root).device().state().admission(mac(One))->owner;

    field.console("unlink " + field.text(One));
    require(field.becomes(One, "waiting -"), "unlinked");
    field.console("link altar " + field.text(One));
    require(field.becomes(One, "joined altar") && field.node(Root).device().state().admission(mac(One))->owner > owner,
            "admitted again, with a new owner number");
    require(field.plays(One, "hit") && agrees(field, One), "its new records reach the root");
}

/// Changed to shrine while the root's answer does not reach it, then back to altar: the root admits it anew each time,
/// and the device keeps the latest owner number, also after a reboot.
void there_and_back_unanswered(Field& field) {
    require(field.becomes(One, "waiting -"), "a device waits");
    field.console("link altar " + field.text(One));
    require(field.becomes(One, "joined altar"), "linked");
    field.start();
    field.pass(3000ms);
    require(field.plays(One, "hit") && agrees(field, One), "it plays altar");
    const auto first = field.node(Root).device().state().admission(mac(One))->owner;

    field.resident(One).no_answers = true;
    field.console("link shrine " + field.text(One));
    for (int i = 0; i < 3000; ++i) {
        const auto* admission = field.node(Root).device().state().admission(mac(One));

        if (admission && admission->class_index == 1)
            break;

        field.pass(20ms);
    }

    field.pass(1000ms);
    field.console("link altar " + field.text(One));
    field.pass(1000ms);
    field.resident(One).no_answers = false;
    require(field.becomes(One, "joined altar") && agrees(field, One), "back to altar");
    const auto latest = field.node(Root).device().state().admission(mac(One))->owner;
    require(latest > first + 1, "a new owner number for altar");
    require(field.node(One).device().state().admission(mac(One))->owner == latest, "which the device keeps");

    field.restart(One);
    field.pass(3000ms);
    require(field.node(One).device().state().admission(mac(One))->owner == latest &&
                field.plays(One, "hit") && agrees(field, One),
            "after a reboot too");
}

/// A class changed in the game, and the power goes after the device's journal started over but before its flash kept
/// the class: at boot the journal's word counts, and it plays the new class with no record of the old one.
void cut_before_store(Field& field) {
    require(field.becomes(One, "waiting -"), "a device waits");
    field.console("link altar " + field.text(One));
    require(field.becomes(One, "joined altar"), "linked");
    field.start();
    field.pass(3000ms);
    require(field.plays(One, "hit") && field.plays(One, "hit") && agrees(field, One), "it plays altar");

    field.resident(One).unstored = true;
    field.console("link shrine " + field.text(One));
    for (int i = 0; i < 1000 && !field.plays(One, "heal"); ++i)
        field.pass(20ms);

    require(field.resident(One).linked == "altar", "its flash still says altar");
    field.resident(One).unstored = false;
    field.resident(One).deaf = true;
    field.restart(One);
    field.pass(1000ms);
    require(field.resident(One).linked == "shrine" && field.plays(One, "heal"),
            "at boot, out of the root's reach, it keeps the journal's class");
    field.resident(One).deaf = false;
    require(field.becomes(One, "joined shrine") && field.plays(One, "heal") && agrees(field, One),
            "and plays shrine, as the root's view does");
}

/// A class changed in the game, then the root and the device reboot: the root's view is of the new class alone, with
/// the device's records since the change, and both play on.
void changed_then_rebooted(Field& field) {
    require(field.becomes(One, "waiting -"), "a device waits");
    field.console("link altar " + field.text(One));
    require(field.becomes(One, "joined altar"), "linked");
    field.start();
    field.pass(3000ms);
    require(field.plays(One, "hit") && field.plays(One, "hit") && agrees(field, One), "it plays altar");

    field.console("link shrine " + field.text(One));
    require(field.becomes(One, "joined shrine") && field.plays(One, "heal") && agrees(field, One),
            "changed in the game, it plays shrine");

    field.restart(Root);
    field.restart(One);
    field.pass(5000ms);
    field.start();
    require(agrees(field, One), "after both reboot the root holds its shrine view, without the altar records");
    require(field.plays(One, "heal") && !field.input(One, "hit") && agrees(field, One), "and they play on");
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

/// A setup stored under a number used already replaces it on the root, and the register names the new copy by its
/// hash: a device with the old copy warns until it is beside the root again, then fetches the new one.
void numbers(Field& field) {
    auto& root = field.node(Root);
    auto& library = root.library();
    require(field.becomes(Own, "joined altar"), "ready");
    const auto value = [&](std::size_t i, std::uint16_t number) {
        return tet::decode_setup(field.node(i).library().read(tet::setup_id(number))).info.front().value;
    };

    // Own hears the register through Two, but not the root.
    field.place(Two, 2);
    field.place(Own, 5);
    auto edited = tet::decode_setup(library.read(tet::setup_id(field.setup)));
    edited.info.front().value = 55;
    library.put(tet::encode(edited));
    require(value(Root, field.setup) == 55, "the root keeps the new one under the same number");
    field.pass(15'000ms);
    field.act(Own, [](tet::test::Node& n, std::uint64_t local) { n.tick(local); });
    require(value(Own, field.setup) == 100 && field.node(Own).warning().find("differs") != std::string::npos &&
                !field.node(Own).hardware()._warning.empty() && !field.node(Own).error(),
            "away from the root, a device with the old copy warns and plays on");

    field.place(Own, 0);
    for (int i = 0; i < 120 && value(Own, field.setup) != 55; ++i)
        field.pass(1000ms);

    field.act(Own, [](tet::test::Node& n, std::uint64_t local) { n.tick(local); });
    require(value(Own, field.setup) == 55 && field.node(Own).warning().empty() &&
                field.node(Own).hardware()._warning.empty(),
            "beside the root it fetches the new copy, and the warning is over");
    require(field.becomes(Own, "joined altar") && field.plays(Own, "hit") == false, "and it plays again, paused");

    edited.number = 2;
    library.put(tet::encode(edited));
    field.act(Root, [&](tet::test::Node& n, std::uint64_t local) { n.create_session(2, local); });
    require(field.becomes(Own, "joined altar") && root.current_setup() == 2, "a new number");
    require(value(Own, 2) == 55, "reaches every device near the root");
}

/// A device that holds a setup of another game under the number the register names takes the root's.
void another_game(Field& field) {
    auto yesterday = tet::decode_setup(field.node(Root).library().read(tet::setup_id(field.setup)));
    yesterday.game = "yesterday";
    yesterday.info.front().value = 7;
    field.node(Late).library().put(tet::encode(yesterday));
    field.place(Late, 0);
    require(field.becomes(Late, "waiting -"), "it waits for a class");
    require(tet::decode_setup(field.node(Late).library().read(tet::setup_id(field.setup))).info.front().value == 100,
            "with the root's setup");
}

/// A class changed in the game while the root does not hear the device's joins: its records of the new class wait
/// for the new admission, and none reaches the root's view of the old class.
void relinked_unheard(Field& field) {
    require(field.becomes(One, "waiting -"), "a device waits");
    field.console("link altar " + field.text(One));
    require(field.becomes(One, "joined altar"), "linked");
    field.start();
    field.pass(3000ms);
    require(agrees(field, One), "it plays altar");

    field.resident(Root).no_joins = true;
    field.console("link shrine " + field.text(One));

    for (int i = 0; i < 1000 && field.resident(One).linked != "shrine"; ++i)
        field.pass(20ms);

    field.pass(200ms);
    require(field.plays(One, "heal"), "it plays shrine at once");
    field.pass(60'000ms);
    const auto* old = field.node(Root).partial()->views()->device(mac(One));
    require(old->class_index == 0 && old->admitted == 0, "its new records do not reach the old view");

    field.resident(Root).no_joins = false;
    require(field.becomes(One, "joined shrine") && agrees(field, One), "once admitted again, they reach the new one");
}

/// The root admits a relinked device again, then loses its power before its next poll: its journal holds the old
/// class's records, which its view of the new class does not take.
void cut_after_readmission(Field& field) {
    require(field.becomes(One, "waiting -"), "a device waits");
    field.console("link altar " + field.text(One));
    require(field.becomes(One, "joined altar"), "linked");
    field.start();
    field.pass(3000ms);
    require(field.plays(One, "hit") && field.plays(One, "hit") && agrees(field, One), "it plays altar");

    field.resident(Root).no_joins = true;
    field.console("link shrine " + field.text(One));

    for (int i = 0; i < 1000 && field.resident(One).linked != "shrine"; ++i)
        field.pass(20ms);

    field.resident(Root).no_poll = true;
    field.resident(Root).no_joins = false;

    for (int i = 0; i < 3000; ++i) {
        const auto* admission = field.node(Root).device().state().admission(mac(One));

        if (admission && admission->class_index == 1)
            break;

        field.pass(20ms);
    }

    field.restart(Root);
    field.resident(Root).no_poll = false;
    field.pass(5000ms);
    field.start();
    require(field.plays(One, "heal") && agrees(field, One), "the root's view is of shrine alone");
}

/// A class linked in one setup does not outlive it: in a session of another setup, whose notes say nothing of the
/// device and whose row gives it altar, the root takes the link back and the device plays its row.
void link_of_another_setup(Field& field) {
    require(field.becomes(Own, "joined altar"), "it joins by itself");
    field.console("link shrine " + field.text(Own));
    require(field.becomes(Own, "joined shrine"), "then as linked");

    auto& library = field.node(Root).library();
    auto fresh = tet::decode_setup(library.read(tet::setup_id(field.setup)));
    fresh.number = 3;
    tet::Setup::Row row;
    row.match = tet::Setup::Row::mac_match;
    row.id = mac(Own);
    row.class_name = "altar";
    fresh.rows.push_back(row);
    library.put(tet::encode(fresh));
    field.act(Root, [&](tet::test::Node& n, std::uint64_t local) { n.create_session(3, local); });
    require(field.becomes(Own, "joined altar") && field.resident(Own).linked.empty(), "its row counts");
}

/// Unlinked while it joins with the class, then told nothing more: the root tells again until it hears.
void unlinked_while_joining(Field& field) {
    require(field.becomes(One, "waiting -"), "a device waits");
    field.console("link shrine " + field.text(One));
    field.pass(500ms);
    field.console("unlink " + field.text(One));
    require(field.becomes(One, "waiting -") && field.resident(One).linked.empty(), "the unlink counts");
    field.pass(30'000ms);
    require(field.listed(One) == "waiting -" && field.resident(One).linked.empty(), "for good");
}

/// Unlinked, a device declares again what it declared by itself; a new session does not remember what it was told.
void declared_again(Field& field) {
    require(field.becomes(Own, "joined altar"), "it joins by itself");
    field.console("link shrine " + field.text(Own));
    require(field.becomes(Own, "joined shrine"), "then as linked");
    field.console("unlink " + field.text(Own));
    require(field.becomes(Own, "joined altar") && field.resident(Own).linked.empty() &&
                field.resident(Own).class_name == "altar",
            "unlinked, it plays the class it declares");
    field.console("link shrine " + field.text(Own));
    require(field.becomes(Own, "joined shrine"), "and is linked in the running session");

    // A third of the frames are lost, so now and then all three copies of the word are: the organizer says it again.
    for (int tries = 0; tries < 3 && !field.resident(Own).linked.empty(); ++tries) {
        field.console("unlink " + field.text(Own));
        field.pass(7000ms);
    }

    require(field.becomes(Own, "joined altar"), "once more");

    auto& library = field.node(Root).library();
    auto fresh = tet::decode_setup(library.read(tet::setup_id(field.setup)));
    fresh.number = 3;
    library.put(tet::encode(fresh));
    field.act(Root, [&](tet::test::Node& n, std::uint64_t local) { n.create_session(3, local); });
    require(field.becomes(Own, "joined altar"), "a setup whose notes say nothing of it takes it as it declares");
}

/// Word of a class only counts from the root and of this session.
void told_wrongly(Field& field) {
    require(field.becomes(One, "waiting -") && field.becomes(Own, "joined altar"), "ready");
    const auto session = static_cast<std::uint32_t>(field.session());
    const auto told = [&](std::size_t to, std::size_t from, std::uint32_t of) {
        field.act(to, [&](tet::test::Node& n, std::uint64_t local) {
            n.receive(mac(from),
                      tet::LinkFrame{
                          .session = of, .id = mac(to), .what = tet::LinkFrame::What::Link, .class_name = "shrine"}
                          .encode(),
                      local);
        });
        field.pass(3000ms);
    };
    told(One, Two, session);
    told(One, Root, session + 1);
    require(field.listed(One) == "waiting -", "from another device, and of another session");
    field.act(One, [&](tet::test::Node& n, std::uint64_t local) {
        n.receive(mac(Root),
                  tet::LinkFrame{.session = session, .id = mac(One), .what = tet::LinkFrame::What::Link, .class_name = "shrine"}
                      .encode(),
                  local);
    });
    require(field.resident(One).linked == "shrine", "unlike this");
    for (int i = 0; i < 60 && !field.resident(One).linked.empty(); ++i)
        field.pass(1000ms);

    require(field.resident(One).linked.empty() && field.becomes(One, "waiting -"),
            "a class the root's notes do not hold the root takes away");
}

/// What devices say is the organizer's text: nothing but words of a sane length; a class must suit the device's type.
void said_by_radio(Field& field) {
    field.pass(5000ms);
    const auto session = static_cast<std::uint32_t>(field.session());
    const auto say = [&](std::size_t i, const std::string& type, const std::string& name) {
        field.act(Root, [&](tet::test::Node& n, std::uint64_t local) {
            n.receive(mac(i),
                      tet::JoinFrame{.session = session,
                                     .class_index = tet::JoinFrame::no_class,
                                     .type = type,
                                     .name = name}
                          .encode(),
                      local);
        });
    };
    say(20, "generic", "a\nTET ERROR boo");
    say(21, "generic", "x y");
    say(22, "gen eric", "x");
    say(23, std::string(65, 'x'), "x");
    say(24, "door", "x");

    for (std::size_t i = 20; i < 24; ++i)
        require(field.listed(i).empty(), "not a word");

    require(field.listed(24) == "waiting -", "words");

    for (int at = 0; at < 3; ++at) {
        const auto line = field.console("devices " + std::to_string(at));
        require(std::ranges::count(line, ' ') == 22 && line.find('\n') == std::string::npos, "one line of 23 words");
    }

    // A device's own colour and marking, as its join says them, end its line.
    field.act(Root, [&](tet::test::Node& n, std::uint64_t local) {
        n.receive(mac(25),
                  tet::JoinFrame{.session = session, .class_index = tet::JoinFrame::no_class,
                                 .type = "generic", .marker = tet::Marker{.colour = 2, .marking = 0x11}}
                      .encode(),
                  local);
    });
    bool marked = false;

    for (int at = 0; at < 8; ++at) {
        const auto line = field.console("devices " + std::to_string(at));
        marked |= line.find(" " + field.text(25) + " waiting ") != std::string::npos && line.ends_with(" 2 11");
    }

    require(marked, "its colour and marking listed");

    require(!field.node(Root).library().contains(tet::notes_id(field.setup)), "no notes yet");
    require(field.console("link altar " + field.text(24)).find("has no device adapter for door") != std::string::npos &&
                !field.node(Root).library().contains(tet::notes_id(field.setup)),
            "refused before anything is saved");
}

/// The second word of two counts; and one that could not join, as the root was away, may be told the same again.
void told_again(Field& field) {
    require(field.becomes(One, "waiting -"), "a device waits");
    field.console("link altar " + field.text(One));
    field.console("link shrine " + field.text(One));
    require(field.becomes(One, "joined shrine"), "the last word counts");

    require(field.becomes(Two, "waiting -"), "another waits");
    field.act(Two, [&](tet::test::Node& n, std::uint64_t local) {
        const auto session = static_cast<std::uint32_t>(n.device().state().session);
        n.receive(mac(Root),
                  tet::LinkFrame{
                      .session = session, .id = mac(Two), .what = tet::LinkFrame::What::Link, .class_name = "altar"}
                      .encode(),
                  local);
        field.resident(Root).off = true;
    });
    field.pass(90'000ms);
    require(!field.node(Two).error() && field.node(Two).problem() == "waiting for the root", "nobody answers it");
    field.resident(Root).off = false;
    field.pass(5000ms);
    field.console("link altar " + field.text(Two));
    require(field.becomes(Two, "joined altar"), "until it is told again");
}

/// Another word while it joins by the first, which the root has not heard: it joins by the last alone.
void told_while_joining(Field& field) {
    require(field.becomes(One, "waiting -"), "a device waits");
    field.console("link altar " + field.text(One));
    field.resident(Root).deaf = true;

    for (int i = 0; i < 1000 && field.resident(One).linked.empty(); ++i)
        field.pass(20ms);

    field.pass(1000ms);
    field.console("link shrine " + field.text(One));

    // A third of the frames are lost, and the root tells again every 6 s.
    for (int i = 0; i < 1000 && field.resident(One).linked != "shrine"; ++i)
        field.pass(20ms);

    field.pass(1000ms);
    require(field.resident(One).linked == "shrine" && field.node(One).status() == tet::test::Node::Status::Loaded &&
                !field.node(Root).device().state().admission(mac(One)),
            "told twice, it plays its last class, not admitted yet");
    field.resident(Root).deaf = false;
    field.pass(20'000ms);
    require(field.listed(One) == "joined shrine", "the last it was told, at once");
}

/// A power cut between the root's admitting it and its hearing so.
void cut_before_it_hears(Field& field) {
    require(field.becomes(One, "waiting -"), "a device waits");
    field.console("link altar " + field.text(One));
    require(field.becomes(One, "joined altar"), "linked");
    field.console("unlink " + field.text(One));
    require(field.becomes(One, "waiting -"), "unlinked");
    field.console("link shrine " + field.text(One));

    for (int i = 0; i < 1000 && field.node(One).status() == tet::test::Node::Status::Unassigned; ++i)
        field.pass(20ms);

    field.resident(One).deaf = true;

    for (int i = 0; i < 1000 && !field.node(Root).device().state().admission(mac(One)); ++i)
        field.pass(20ms);

    require(field.node(Root).device().state().admission(mac(One)), "it is admitted and does not know");
    field.restart(One);
    field.resident(One).deaf = false;
    field.start();
    require(field.plays(One, "heal"), "it plays all the same");
}

/// A relink keeps the session and the organizer's params; what is played stays in a full library.
void params_relinked(Field& field) {
    require(field.console("param hit 10") == "TET OK param hit 10" && field.becomes(One, "waiting -"), "ready");
    const auto bytes = field.node(Root).device().state().timeline.bytes();
    require(field.console("param hit 10") == "TET OK param hit 10" &&
                field.node(Root).device().state().timeline.bytes() == bytes,
            "the same value costs nothing");
    field.console("link altar " + field.text(One));
    require(field.becomes(One, "joined altar"), "joined");
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) {
        n.change(std::array{tet::shared::Part{.operation = tet::shared::Operation::Set, .slot = 0, .amount = 777}}, local);
    });
    const auto session = field.session();
    field.console("link shrine " + field.text(One));
    require(field.session() == session && field.console("params 1") == "TET OK params 3 hit 10 1 1000",
            "the same session, the value");
    require(field.becomes(One, "joined shrine"), "and again");
    field.start();
    field.pass(3000ms);
    require(field.plays(Own, "hit") && field.shows(Own, "boss=767"), "played with, and the boss's points");

    auto& library = field.node(Root).library();
    const auto game = field.node(Root).device().state().game;
    auto setup = tet::decode_setup(library.read(tet::setup_id(field.setup)));
    setup.number = 100;
    library.put(tet::encode(setup));
    field.act(Root, [&](tet::test::Node& n, std::uint64_t local) { n.create_session(100, local); });
    field.pass(100ms);

    bool full = false;

    for (setup.number = 101; setup.number < 3000 && !full; ++setup.number) {
        try {
            library.put(tet::encode(setup));
        } catch (const std::runtime_error&) {
            full = true;
        }
    }

    require(full, "setups are never dropped: too many fill the library");
    require(library.contains(tet::setup_id(100)) && library.contains(game), "and what is played stays");
}

/// The organizer changes a runtime param (docs/rules.md): before the start, during the game,
/// while a device is out of reach and while the game is paused; a late device and reboots.
void params_changed(Field& field) {
    require(field.console("params 1") == "TET OK params 3 hit 100 1 1000", "a runtime param of three");
    require(field.console("params 3") == "TET OK params 3", "and no more");
    require(field.console("param hit 1001") == "ERROR hit is from 1 through 1000" &&
                field.console("param hit 0").starts_with("ERROR") && field.console("param hit") .starts_with("ERROR") &&
                field.console("param heal 5") == "ERROR the game has no runtime param heal",
            "a value out of range, none and another param are refused");

    require(field.console("param hit 10") == "TET OK param hit 10", "changed before the start");
    require(field.becomes(One, "waiting -"), "a device waits");
    field.console("link altar " + field.text(One));
    require(field.becomes(One, "joined altar") && field.becomes(Own, "joined altar"), "two altars");
    field.start();
    field.pass(5000ms);

    require(field.shows(One, "boss=1000"), "a whole boss");
    require(field.plays(One, "hit"), "a hit");
    require(field.shows(One, "boss=990"), "the value from before the start");
    field.pass(10'000ms);
    require(field.shows(Own, "boss=990"), "everywhere");

    field.place(Own, 5000);
    require(field.console("param hit 200") == "TET OK param hit 200", "changed during the game");
    field.pass(5000ms);
    require(field.console("params 1") == "TET OK params 3 hit 200 1 1000", "as the list says");
    require(field.plays(One, "hit") && field.shows(One, "boss=790"), "who heard it plays by the new value");
    require(field.plays(Own, "hit") && field.shows(Own, "boss=980"), "who did not, by the old one");

    field.place(Own, 0);
    field.pass(20'000ms);
    require(field.shows(One, "boss=780") && field.shows(Own, "boss=780"), "a hit counts as it was made");
    require(field.plays(Own, "hit"), "once it has heard");
    field.pass(5000ms);
    require(field.shows(One, "boss=580"), "its hits are the new ones");

    // Reboots replay the hits at the values they were made with.
    field.restart(One);
    field.restart(Own);
    field.restart(Root);
    field.pass(10'000ms);
    require(field.console("param hit 3") == "TET OK param hit 3", "changed while a reboot of the root pauses the game");
    field.start();
    field.pass(5000ms);
    require(field.shows(One, "boss=580") && field.shows(Own, "boss=580") && field.shows(Root, "boss=580"),
            "every device replays the same");
    require(field.console("params 1") == "TET OK params 3 hit 3 1 1000", "the root knows the value");

    // A device that joins late plays by the last value.
    field.place(Late, 0);
    require(field.becomes(Late, "waiting -"), "a late device");
    field.console("link altar " + field.text(Late));
    require(field.becomes(Late, "joined altar") && field.plays(Late, "hit"), "joins");
    field.pass(10'000ms);
    require(field.shows(Late, "boss=577") && field.shows(One, "boss=577"), "and hits as everyone");

    // The timeline takes only so many.
    std::string answer;
    int changes = 0;

    for (; changes < 1000 && !answer.starts_with("ERROR"); ++changes)
        answer = field.console("param hit " + std::to_string(1 + changes % 2));

    require(field.node(Root).device().fits(1, {}, tet::test::Node::param_reserve - 20), "the game keeps its room");
    require(answer == "ERROR the session's timeline or the root's journal is full" && changes > 100, "until it is full");
    std::cout << changes - 1 << " more changes fit\n";
    require(field.console("params 1") == "TET OK params 3 hit " + std::to_string(1 + (changes - 2) % 2) + " 1 1000",
            "the refused one changed nothing");
    field.pass(60'000ms);
    require(field.plays(One, "hit"), "and the game goes on");
}

} // namespace

/// A device that changes class and comes back starts the class over, with a new journal session whose requests its
/// outbox numbers from 1 again. The partial root takes them as new, not as repeats of the ones it applied before.
/// A device that changes class and comes back starts the class over in a new journal session, which carries its
/// unacknowledged requests, or else its newest, so that it numbers its requests on. The partial root, which numbers
/// requests by device, applies each one, before and after (docs/sessions.md).
void requests_relinked(Field& field) {
    // Each request the root applies adds one to its storms, the root class's first state word.
    const auto storms = [&] {
        const auto* session = field.node(Root).partial();
        return session && session->root() ? session->root()->value(0) : 0u;
    };
    std::uint64_t sent = 0;
    const auto alarms = [&](std::uint64_t count) {
        for (std::uint64_t i = 0; i < count; ++i, ++sent)
            require(field.input(One, "alarm"), "an alarm");

        for (int waited = 0; waited < 120 && storms() < sent; ++waited)
            field.pass(1000ms);

        return storms() == sent;
    };
    const auto plays = [&](const char* name, const char* event) {
        const auto played = field.console(std::string("link ") + name + " " + field.text(One)) == "TET OK link 1" &&
                            field.becomes(One, std::string("joined ") + name) && field.plays(One, event);
        sent += played && std::string(event) == "alarm";
        return played;
    };

    require(field.becomes(One, "waiting -"), "it waits");
    field.start();
    require(plays("pack", "alarm"), "linked, it plays");
    require(alarms(3), "the root applies its first requests");

    require(plays("tent", "pay"), "another class");
    require(plays("pack", "alarm"), "and back: it starts the class over");
    require(alarms(2), "the root applies the requests of its new start too");

    field.restart(One);
    field.pass(5000ms);
    require(alarms(2), "and after it reboots");
}

/**
 * The setup `linkManually` writes, with a manual row of `first` and of `second`, and a row of Two's MAC that names `first`;
 * Own declares `second`. A class taken away by the root is gone in the same
 * session, as without those rows, and a device linked by hand takes its manual row's values.
 */
struct Manual {
    static constexpr std::uint32_t by_hand = 7, by_mac = 5; ///< Every value a row of `first` gives.

    Field& field;
    std::string first, second;

    Manual(Field& of, std::string first_class, std::string second_class)
        : field(of), first(std::move(first_class)), second(std::move(second_class)) {
        auto& library = field.node(Root).library();
        const auto index = tet::decode_package_index(library.package_source(field.node(Root).device().state().game));
        auto fresh = tet::decode_setup(library.read(tet::setup_id(field.setup)));
        fresh.number = 3;

        const auto add = [&](std::uint8_t match, std::uint64_t id, const std::string& class_name, std::uint32_t value) {
            tet::Setup::Row row;
            row.match = match;
            row.id = id;
            row.class_name = class_name;

            for (const auto& key : index.keys) {
                if (class_name == first && key.source == tet::PackageIndex::KeySource::Row)
                    row.values.push_back({.key = key.key, .value = value});
            }

            fresh.rows.push_back(row);
        };
        add(tet::Setup::Row::manual_match, 0, first, by_hand);
        add(tet::Setup::Row::manual_match, 0, second, 0);
        add(tet::Setup::Row::mac_match, mac(Two), first, by_mac);
        library.put(tet::encode(fresh));

        field.resident(Own).class_name = second;
        field.restart(Own);
        new_session();
    }

    void new_session() {
        field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.create_session(3, local); });
    }

    /// Passes time until `i` keeps no class, for at most two minutes, then until the root heard what it does now.
    bool taken(std::size_t i) {
        for (int tries = 0; tries < 120 && !field.resident(i).linked.empty(); ++tries)
            field.pass(1000ms);

        field.pass(15'000ms);
        return field.resident(i).linked.empty();
    }

    /// Links `i` to `class_name`, which it joins with.
    bool link(std::size_t i, const std::string& class_name) {
        return field.console("link " + class_name + " " + field.text(i)) == "TET OK link 1" &&
               field.becomes(i, "joined " + class_name);
    }

    /// Whether `i` joined with setup row `row` and, in a class with values of its own, plays by `value`.
    bool plays_row(std::size_t i, std::uint8_t row, std::uint32_t value) {
        const auto* admission = field.node(Root).device().state().admission(mac(i));
        const auto* session = field.node(i).partial();

        if (!admission || admission->row != row || !session || !session->local()) {
            std::cerr << i << " joined with row " << (admission ? int(admission->row) : -1) << ", not " << int(row) << "\n";
            return false;
        }

        // The artefact of ghostbuster: its three params, then its fields in name order: `chargeRate` and `drainRate` after two.
        return first != "artefact" || (session->local()->value(5) == value && session->local()->value(6) == value);
    }
};

/// A class kept from an earlier game, which the notes of this setup do not hold, is taken away.
void kept_class_taken(Manual& manual) {
    auto& field = manual.field;
    field.resident(One).linked = manual.first;
    field.restart(One);
    manual.new_session();
    require(manual.taken(One) && field.listed(One) == "waiting -", "a class kept from an earlier game is taken away");
    field.restart(One);
    field.pass(15'000ms);
    require(field.listed(One) == "waiting -", "also after a reboot");
    require(manual.link(One, manual.first) && manual.plays_row(One, 0, Manual::by_hand),
            "linked again, it takes the manual row's values");
}

/// An unlink counts at once, whatever else gives the device a class.
void unlinked_from_manual_row(Manual& manual) {
    auto& field = manual.field;
    const auto session = field.session();
    require(field.becomes(One, "waiting -"), "a device waits");
    require(manual.link(One, manual.first) && manual.plays_row(One, 0, Manual::by_hand), "linked by hand");
    field.console("unlink " + field.text(One));
    require(manual.taken(One) && field.listed(One) == "waiting -", "unlinked, it waits");

    require(manual.link(One, manual.second) && manual.link(One, manual.first) &&
                manual.plays_row(One, 0, Manual::by_hand),
            "relinked to another class and back");

    // The power goes after its journal has the unlink, before its flash has.
    field.resident(One).unstored = true;
    field.console("unlink " + field.text(One));

    for (int i = 0; i < 6000 && field.node(One).status() != tet::test::Node::Status::Unassigned; ++i)
        field.pass(20ms);

    require(field.node(One).status() == tet::test::Node::Status::Unassigned && field.resident(One).linked == manual.first,
            "unlinked, not yet stored");
    field.resident(One).unstored = false;
    field.restart(One);
    require(manual.taken(One) && field.listed(One) == "waiting -", "a reboot right after the unlink keeps it");

    require(field.becomes(Two, "joined " + manual.first) && manual.plays_row(Two, 2, Manual::by_mac),
            "a row of its MAC gives a device its class");
    require(manual.link(Two, manual.second), "linked to another");
    field.console("unlink " + field.text(Two));
    require(manual.taken(Two) && field.listed(Two) == "joined " + manual.first &&
                manual.plays_row(Two, 2, Manual::by_mac),
            "unlinked, its row counts");

    require(field.becomes(Own, "joined " + manual.second), "a device declares its class");
    require(manual.link(Own, manual.first) && manual.plays_row(Own, 0, Manual::by_hand), "linked to another");
    field.console("unlink " + field.text(Own));
    require(manual.taken(Own) && field.listed(Own) == "joined " + manual.second, "unlinked, it plays what it declares");
    require(field.session() == session, "all in one session");
}

int main(int argc, char** argv) {
    require(argc == 2 || argc == 4, "usage: linking_schwi_tests <raid-boss package> [<partial-packs package> <ghostbuster package>]");
    std::ifstream in(argv[1], std::ios::binary);
    const std::vector<std::uint8_t> package{std::istreambuf_iterator<char>(in), {}};

    {
        Field field(package);
        linked(field);
        placed(field);
        changed(field);
        played(field);
    }

    if (const char* only = std::getenv("TET_ONLY")) {
        const std::map<std::string, void (*)(Field&)> named{
            {"lobby", relinked_in_lobby}, {"another", another_game}, {"unheard", relinked_unheard},
            {"cut", cut_after_readmission}, {"setup", link_of_another_setup}, {"unlinked", unlinked_while_joining},
            {"numbers", numbers}, {"back", unlinked_and_back}, {"store", cut_before_store}, {"there", there_and_back_unanswered}, {"wrongly", told_wrongly}, {"declared", declared_again}};
        Field field(package);
        named.at(only)(field);
        return 0;
    }

    for (const auto test : {relinked_in_lobby, unlinked_and_back, cut_before_store, there_and_back_unanswered, another_game, relinked_unheard, cut_after_readmission,
                            link_of_another_setup, unlinked_while_joining, changed_then_rebooted, told_later, numbers, declared_again, told_wrongly, said_by_radio, told_again,
                            cut_before_it_hears, told_while_joining, params_relinked, params_changed}) {
        Field field(package);
        test(field);
    }

    for (const auto test : {kept_class_taken, unlinked_from_manual_row}) {
        Field field(package);
        Manual manual(field, "altar", "shrine");
        test(manual);
    }

    if (argc == 4) {
        std::ifstream bench_in(argv[2], std::ios::binary);
        const std::vector<std::uint8_t> bench{std::istreambuf_iterator<char>(bench_in), {}};
        root_type = tet::RootType::Partial;
        Field field(bench);
        requests_relinked(field);

        std::ifstream values_in(argv[3], std::ios::binary);
        const std::vector<std::uint8_t> values{std::istreambuf_iterator<char>(values_in), {}};

        for (const auto test : {kept_class_taken, unlinked_from_manual_row}) {
            Field other(values);
            Manual manual(other, "artefact", "ghost");
            test(manual);
        }
    }

    std::cout << "linking by hand Schwi tests passed\n";
}
