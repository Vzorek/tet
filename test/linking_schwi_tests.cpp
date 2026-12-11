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
    bool off = false;  ///< It neither polls nor hears.
    bool deaf = false; ///< It polls but does not hear.
    std::string class_name; ///< What it declares.
    std::string linked;     ///< The class linked to it, as its flash keeps it.
    int blinks = 0;
    esp_partition_t journal{64 * 4096}, first{32 * 4096}, second{32 * 4096};
    std::mt19937_64 random;
    SchwiTransport transport;
    std::unique_ptr<Router> router;
    std::unique_ptr<tet::test::Node> node;

    explicit Resident(std::size_t i)
        : index(i), class_name(i == Root ? "game" : i == Own ? "altar" : ""), skew(1000 + 333'333 * i), random(i),
          transport(SchwiAddress{.value = static_cast<std::uint8_t>(i + 1)}) {
        boot();
        transport.register_callback([this, lost = std::mt19937(static_cast<unsigned>(i))](Packet packet) mutable {
            if (lost() % 3 && !off && !deaf)
                router->handle_packet(packet);
        });
    }

    /// Starts the node again on its storage, as after a power cut.
    void boot() {
        node.reset();
        router = std::make_unique<Router>(transport, Router::Config{.ttl = tet::fixed_flood_ttl});
        node = std::make_unique<tet::test::Node>(
            tet::test::Node::Storage{.journal = &journal, .first_library = &first, .second_library = &second},
            mac(index), "generic", class_name, Router::max_payload_size, index == Root, [this] { return random(); },
            tet::RootType::Full);
        node->set_stored_class(linked);
        node->on_link = [this](const std::string& given) { linked = given; };
        node->on_blink = [this] { ++blinks; };
        node->send = [this](const std::vector<std::uint8_t>& bytes, std::uint8_t ttl) {
            router->send(packet(bytes), ttl);
        };
        node->send_nearby = [this](const std::vector<std::uint8_t>& bytes) { router->send(packet(bytes), 1); };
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
                state.resident->transport.handle_radio_receive(event.payload);
            }));
        const auto index = tet::decode_package_index(package);
        tet::Setup plan{.number = 1, .name = "raid-boss", .game = index.name};

        for (const auto& key : index.keys)
            plan.info.push_back({.key = key.key, .value = 100});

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
    require(line.find(" generic ") != std::string::npos && line.ends_with(" - 686f6d65 9c4 2710 4272c3a16e61 - - - - -"),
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

/// A setup stored under a number used already replaces it on the root; a device that has the old one keeps it.
void numbers(Field& field) {
    auto& root = field.node(Root);
    auto& library = root.library();
    require(field.becomes(Own, "joined altar"), "ready");

    auto edited = tet::decode_setup(library.read(tet::setup_id(field.setup)));
    edited.info.front().value = 55;
    library.put(tet::encode(edited));
    require(tet::decode_setup(library.read(tet::setup_id(field.setup))).info.front().value == 55,
            "the root keeps the new one under the same number");

    field.act(Root, [&](tet::test::Node& n, std::uint64_t local) { n.create_session(field.setup, local); });
    require(field.becomes(Own, "joined altar"), "a new session of it");
    require(tet::decode_setup(field.node(Own).library().read(tet::setup_id(field.setup))).info.front().value == 100,
            "a device that had the old one keeps it: the organizer must use a new number");

    edited.number = 2;
    library.put(tet::encode(edited));
    field.act(Root, [&](tet::test::Node& n, std::uint64_t local) { n.create_session(2, local); });
    require(field.becomes(Own, "joined altar") && root.current_setup() == 2, "a new number");
    require(tet::decode_setup(field.node(Own).library().read(tet::setup_id(2))).info.front().value == 55,
            "reaches every device near the root");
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
    field.console("unlink " + field.text(Own));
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
    told(One, Root, session);
    require(field.resident(One).linked == "shrine", "unlike this");
}

/// What devices say is the organizer's text: nothing but words of a sane length; a class must suit the device's type.
void said_by_radio(Field& field) {
    field.pass(5000ms);
    const auto session = static_cast<std::uint32_t>(field.session());
    const auto say = [&](std::size_t i, const std::string& type, const std::string& name) {
        field.act(Root, [&](tet::test::Node& n, std::uint64_t local) {
            n.receive(mac(i),
                      tet::JoinFrame{.session = session,
                                     .id = mac(i),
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
        require(std::ranges::count(line, ' ') == 20 && line.find('\n') == std::string::npos, "one line of 21 words");
    }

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
    field.pass(5000ms);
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

    for (const auto test : {changed_then_rebooted, told_later, numbers, declared_again, told_wrongly, said_by_radio, told_again,
                            cut_before_it_hears, told_while_joining, params_relinked, params_changed}) {
        Field field(package);
        test(field);
    }

    std::cout << "linking by hand Schwi tests passed\n";
}
