// Shared values (docs/full-root.md) through Node over the Schwi radio, every reception lost one time in three:
// the raid-boss example with its boss on the root, two altars in the west, a shrine in the east and an altar that
// comes late. Two groups apart, one of which hands the other's hits to the root, where they count when they happened;
// everyone converges on the root's value after a device's reboot, the root's, a late joiner, a pause and a long
// scramble, with no write lost or counted twice; the root's own event changes the value too; events whose condition did
// not hold when they happened are listed.
#include "../devices/common/corrections_console.hpp"
#include "support/recording_hardware.hpp"
#include "support/runtime_packages.hpp"
#include "support/schwi_common.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <random>
#include <source_location>
#include <string>
#include <vector>

namespace {

namespace tet = bricks::tet;
using namespace tet::test;
using namespace std::string_literals;

enum : std::size_t { Root, West, Wing, East, Late, Count };

constexpr std::array classes{"game", "altar", "altar", "shrine", "altar"};

constexpr std::uint64_t mac(std::size_t index) {
    return 0x02'00'00'00'00'00ULL + index + 1;
}

struct Act {
    std::function<void(std::uint64_t local_ms)> run;
};

struct Resident {
    std::size_t index;
    std::uint64_t skew;
    std::chrono::milliseconds booted{0};
    std::chrono::milliseconds now{0};
    bool off = false; ///< It neither polls nor hears.
    esp_partition_t journal{64 * 4096};
    bricks::tet::MemoryFileStore library_files{64 * 4096};
    std::mt19937_64 random;
    std::mt19937 lost;
    std::unique_ptr<MeshNetwork> network;
    std::unique_ptr<tet::test::Node> node;

    explicit Resident(std::size_t i) : index(i), skew(1000 + 333'333 * i), random(i), lost(static_cast<unsigned>(i)) {
        boot();
    }

    /// Starts the node again on its storage, as after a power cut.
    void boot() {
        node.reset();
        network = std::make_unique<MeshNetwork>(mac(index), [this] { return local(); });
        node = std::make_unique<tet::test::Node>(
            tet::test::Node::Storage{.journal = &journal, .library = &library_files},
            mac(index), "generic", classes[index], MeshNetwork::payload_bytes, index == Root,
            [this] { return random(); }, tet::RootType::Full);
        network->serve(*node);
    }

    /// Whether it hears the next frame: a third are lost.
    bool hears() {
        return lost() % 3 && !off;
    }

    std::uint64_t local() const {
        return static_cast<std::uint64_t>((now - booted).count()) + skew;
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
        pass(6000ms);
        act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
        pass(3000ms);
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
                    if (!resident(i).off)
                        node(i).poll(local);
                }});

            sim.run_until(schwi::Simulation::TimePoint{now + 20ms});
        }
    }

    /// A power cut: `i` starts again from its journal. A root that does asks its neighbours the time and has paused the
    /// session, which then goes on.
    void restart(std::size_t i) {
        act(i, [this, i](tet::test::Node&, std::uint64_t) {
            resident(i).booted = resident(i).now;
            resident(i).skew = 0;
            resident(i).boot();
        });

        if (i == Root) {
            pass(3000ms);
            act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
        }
    }

    bool input(std::size_t i, const char* event) {
        bool applied = false;
        act(i, [&](tet::test::Node& n, std::uint64_t local) { applied = n.input(event, local); });
        return applied;
    }

    void inputs(std::size_t i, const char* event, int times) {
        for (; times > 0; --times) {
            require(input(i, event), "an input applies");
            pass(300ms);
        }
    }

    /// The boss's hit points on `i`'s screen; -1 if it plays nothing.
    int hp(std::size_t i) {
        act(i, [](tet::test::Node& n, std::uint64_t local) { n.tick(local); });
        const auto text = node(i).hardware()._shown.value_or("");
        return text.starts_with("boss=") ? std::stoi(text.substr(5)) : -1;
    }

    /// Passes time until every one of `who` shows `expected`, for at most a minute.
    bool show(std::vector<std::size_t> who, int expected) {
        const auto agree = [&] { return std::ranges::all_of(who, [&](std::size_t i) { return hp(i) == expected; }); };

        for (int waited = 0; waited < 60 && !agree(); ++waited)
            pass(1000ms);

        if (!agree()) {
            for (const auto i : who)
                std::cerr << classes[i] << ' ' << i << " shows " << hp(i) << '\n';
        }

        return agree();
    }

    /// How far `i`'s clock is ahead of the root's.
    std::int64_t apart(std::size_t i) {
        const auto clock = [&](std::size_t k) {
            return static_cast<std::int64_t>(node(k).device().clock().now(resident(k).local()));
        };
        pass(20ms);
        return clock(i) - clock(Root);
    }

    /// The root has every record of `i` and its view is `i`'s state.
    bool agreed(std::size_t i) {
        const auto* own = node(i).partial();
        const auto* view = node(Root).partial()->views()->device(mac(i));
        return view && view->admitted == own->records().made() && view->view->actual() == own->local()->state() &&
               view->broken.empty();
    }

    const tet::shared::Order& order() {
        return *node(Root).partial()->root()->order();
    }

    const tet::shared::Held& held(std::size_t i) {
        return *node(i).partial()->local()->shared();
    }
};

/// The worked example, docs/full-root.md, but from 1000.
void two_groups(Field& field) {
    require(field.show({Root, West, Wing, East}, 1000), "the boss starts whole");
    field.inputs(West, "hit", 1);
    require(field.show({Root, West, Wing, East}, 900), "a hit shows everywhere");

    // West and East out of the root's reach, apart.
    field.place(West, 1000);
    field.place(Wing, 1000);
    field.place(East, 2000);
    field.inputs(West, "hit", 2);
    field.inputs(Wing, "hit", 1);
    field.inputs(East, "heal", 2);
    require(field.show({West, Wing}, 600), "the west sees its own hits");
    require(field.hp(East) == 1000 && field.hp(Root) == 900, "and no one else does");

    field.place(East, 0);
    require(field.show({Root, East}, 1000), "one heal is wasted on a whole boss");
    field.pass(20'000ms); // Until East has heard so too.

    // East comes west, and brings the hits home alone.
    field.place(East, 1000);
    require(field.show({West, Wing, East}, 700), "the hits on top of the root's answer");
    field.place(East, 0);
    require(field.show({Root, East}, 800), "the hits were first, so no heal was wasted");
    require(field.order().counted(mac(West)) == 3 && field.order().counted(mac(Wing)) == 1, "handed over by another");
    require(field.hp(West) == 700, "the west does not know");

    field.place(West, 0);
    field.place(Wing, 0);
    require(field.show({Root, West, Wing, East}, 800), "until it is back");
    require(field.held(West).writes() == 0 && field.held(East).writes() == 0, "what is counted is forgotten");
}

void reboots(Field& field) {
    field.place(West, 1000);
    field.inputs(West, "hit", 1);
    field.restart(West);
    field.pass(1000ms);
    field.inputs(West, "hit", 1);
    field.restart(Root);
    field.restart(East);
    field.pass(2000ms);
    require(field.hp(Root) == 800, "a root that restarts has its values at once");
    require(field.show({Wing, East}, 800), "and answers on");
    field.place(West, 0);
    require(field.show({Root, West, Wing, East}, 600), "writes from before and after a reboot count once");

    // The last write, and a power cut on both sides at once.
    field.pass(3000ms);
    require(field.input(West, "hit"), "a last hit");
    field.restart(West);
    field.restart(Root);
    require(field.show({Root, West, Wing, East}, 500), "and one just made");
}

void pause(Field& field) {
    field.place(West, 1000);
    field.inputs(West, "hit", 1);
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.pause(local); });
    field.pass(1000ms);
    field.place(West, 0);
    require(field.show({Root, West, Wing, East}, 400), "gossip goes on in a pause");
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
    field.pass(3000ms);
}

/// What the organizer sets long after a pause began comes before what is done after it, also when all power is cut.
void set_in_pause(Field& field) {
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.pause(local); });
    field.pass(120'000ms);
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) {
        n.change(std::vector<tet::shared::Part>{{tet::shared::Operation::Set, 0, 500}}, local);
    });
    field.pass(100ms);

    for (const auto i : {West, Wing, East, Root})
        field.restart(i);

    field.pass(3000ms);
    field.inputs(West, "hit", 1);
    require(field.show({Root, West, Wing, East}, 400), "the hit counts");
}

void late(Field& field) {
    field.place(Late, 0);
    require(field.show({Root, West, Wing, East, Late}, 400), "a late joiner learns the value");
    field.inputs(Late, "hit", 1);
    require(field.show({Root, West, Wing, East, Late}, 300), "and takes part");
}

/// A root that reboots alone, and among devices that stayed on: what is done after they meet counts in order.
void alone(Field& field) {
    const auto apart = [&](std::size_t i) { return field.apart(i); };
    const auto games = [&](std::size_t i) { return field.node(i).device().game_time(field.resident(i).local()); };

    // The root is off for a minute while everyone is away, and starts again alone.
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) {
        n.change(std::vector<tet::shared::Part>{{tet::shared::Operation::Set, 0, 900}}, local);
    });
    require(field.show({Root, West, Wing, East, Late}, 900), "the boss at 900");
    field.place(West, 1000);
    field.place(Wing, 1000);
    field.place(East, 2000);
    field.place(Late, 3000);
    field.resident(Root).off = true;
    field.pass(60'000ms);
    field.resident(Root).off = false;
    field.restart(Root);
    require(apart(East) > 40'000 && apart(East) < 80'000, "its clock is about a minute behind");

    // A clock of another session moves it not.
    const auto tell = [&](std::uint64_t ahead, std::uint64_t session) {
        field.act(Root, [&](tet::test::Node& n, std::uint64_t local) {
            tet::RegisterPacket packet{.state = n.device().state(), .time = n.device().clock().now(local) + ahead};
            packet.state.session = session;
            --packet.state.seq;
            n.receive(mac(East), tet::encode(packet), local);
        });
    };
    const auto session = field.node(Root).device().state().session;
    tell(60'000, session - 1);
    require(apart(East) > 40'000, "a wrong clock is not taken");

    // West comes home, and the root hears its clock.
    const auto before = games(Root);
    field.place(West, 0);
    require(field.show({Root, West}, 900), "one comes home");
    field.pass(3000ms);
    require(std::abs(apart(East)) < 1000 && std::abs(apart(West)) < 1000, "and the root has its time");
    require(games(Root) - before < 60'000, "game time leaves out what it skipped");
    field.inputs(West, "hit", 3);
    require(field.show({Root, West}, 600), "three hits at home");

    field.inputs(East, "heal", 2);
    require(field.show({East}, 1000), "then two heals away, of which the healer sees one wasted");

    for (const auto i : {Wing, East, Late})
        field.place(i, 0);

    require(field.show({Root, West, Wing, East, Late}, 800), "none was: they came after the hits");

    // Again, but only West is there when the root restarts, and it restarts too.
    for (const auto i : {Wing, East, Late})
        field.place(i, 1000.0 * static_cast<double>(i));

    field.restart(West);
    field.restart(Root);
    field.pass(5000ms);
    require(field.hp(West) == 800, "soon answered");
    field.inputs(West, "hit", 3);
    require(field.show({Root, West}, 500), "three more hits");
    field.pass(10'000ms); // the root's clock resumed up to that much ahead
    field.inputs(East, "heal", 4);
    require(field.show({East}, 1000), "two wasted, as the healer sees it");

    for (const auto i : {Wing, East, Late})
        field.place(i, 0);

    require(field.show({Root, West, Wing, East, Late}, 900), "again none was");
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) {
        n.change(std::vector<tet::shared::Part>{{tet::shared::Operation::Set, 0, 300}}, local);
    });
    require(field.show({Root, West, Wing, East, Late}, 300), "and it goes on");
    field.pass(3000ms);
}

/// Others go on far away while the root and West are off for a minute. The root hears of them by West, who visits them, or
/// itself, after it has started a second time.
void go_between(Field& field, bool twice) {
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) {
        n.change(std::vector<tet::shared::Part>{{tet::shared::Operation::Set, 0, 900}}, local);
    });
    require(field.show({Root, West, Wing, East, Late}, 900), "the boss at 900");
    field.pass(12'000ms);
    field.place(West, 1000);

    for (const auto i : {Wing, East, Late})
        field.place(i, 2000);

    field.resident(Root).off = field.resident(West).off = true;
    field.pass(60'000ms);

    for (const auto i : {Root, West}) {
        field.resident(i).off = false;
        field.restart(i);
    }

    field.place(West, 0);
    field.pass(5000ms);
    require(field.apart(East) > 30'000 && std::abs(field.apart(West)) < 1000, "both are behind");
    field.inputs(East, "heal", 2);
    require(field.show({Wing, East, Late}, 1000), "two heals, one of them wasted");
    field.inputs(Wing, "hit", 3);
    require(field.show({Wing, East, Late}, 700), "then three hits");

    if (twice) {
        field.restart(Root);
        field.pass(5000ms);
        field.place(Wing, 0);
    } else {
        field.place(West, 2000);
        field.pass(8000ms);
        field.place(West, 0);
    }

    require(field.show({Root, West}, 700), "in the order they happened");
    require(std::abs(field.apart(East)) < 1000, "and the root has their time");

    for (const auto i : {Wing, East, Late})
        field.place(i, 0);

    require(field.show({Root, West, Wing, East, Late}, 700), "all agree");
    field.pass(3000ms);
}

/// The root's battery is dead for two minutes of play; then all are switched off, and on together.
void switched_on(Field& field) {
    constexpr std::array others{West, Wing, East, Late};
    field.resident(Root).off = true;
    field.pass(120'000ms);

    for (const auto i : others)
        field.resident(i).off = true;

    const auto boot = [&field](std::size_t i) {
        field.resident(i).off = false;
        field.act(i, [&field, i](tet::test::Node&, std::uint64_t) {
            field.resident(i).booted = field.resident(i).now;
            field.resident(i).skew = 0;
            field.resident(i).boot();
        });
    };

    for (const std::size_t i : {Root, West, Wing, East, Late})
        boot(i);

    field.pass(10'000ms);

    for (const auto i : others)
        require(std::abs(field.apart(i)) < 1000 && field.node(i).device().clock()._synchronized, "one clock");

    // And a new session starts at its beginning, also for who was on longer than the root and hears only of the new.
    field.resident(Root).off = true;
    field.pass(60'000ms);

    for (const auto i : others)
        field.resident(i).off = true;

    boot(Root);
    field.pass(3000ms);
    field.act(Root, [&](tet::test::Node& n, std::uint64_t local) { n.create_session(field.setup, local); });

    for (const auto i : others)
        boot(i);

    field.pass(6000ms);
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
    field.pass(3000ms);

    for (const auto i : others) {
        require(std::abs(field.apart(i)) < 1000, "one clock again");
        require(field.node(i).device().game_time(field.resident(i).local()) < 6000, "and no time has passed in the game");
    }

    require(field.input(West, "hit") && field.show({Root, West, Wing, East, Late}, 900), "they play");
}

/// The organizer sets and adds, whatever is heard late, and is warned of an invariant that would not hold.
void organizer(Field& field) {
    using Operation = tet::shared::Operation;
    using Parts = std::vector<tet::shared::Part>;

    const auto change = [&](const Parts& parts) {
        bool made = false;
        field.act(Root, [&](tet::test::Node& n, std::uint64_t local) {
            try {
                n.change(parts, local);
                made = true;
            } catch (const std::invalid_argument&) {
            }
        });
        return made;
    };
    const auto warned = [&](const Parts& parts) {
        std::size_t out = 0;
        field.act(Root, [&](tet::test::Node& n, std::uint64_t local) { out = n.preview(parts, local).size(); });
        return out == 1;
    };
    const auto shown = [&] { return field.node(Root).warning().find("a hundred left") != std::string::npos; };

    field.place(West, 1000);
    field.inputs(West, "hit", 1);
    field.pass(1000ms);
    require(warned({{Operation::Set, 0, 50}}) && !warned({{Operation::Add, 0, -200}}) && !shown(), "a preview");

    // A hit by a device whose clock is far ahead happens when the root hears it, so a set after it overrides it.
    // One three minutes ahead waits a minute: the root's own clock may be behind.
    const auto hit = [&](std::uint32_t when, std::uint16_t number = 1) {
        field.act(Root, [&](tet::test::Node& n, std::uint64_t local) {
            std::vector<std::uint8_t> bytes(100);
            std::optional<tet::shared::Write> hit{
                {.device = 77, .number = number, .when = when, .event = 1, .parts = {{Operation::Add, 0, -1}}}};
            bytes.resize(*tet::shared::WriteFrame::write(
                bytes, static_cast<std::uint32_t>(n.device().state().session), [&] { return std::exchange(hit, std::nullopt); }, [](const auto&) {}));
            n.receive(77, bytes, local);
        });
    };
    const auto later = static_cast<std::uint32_t>(field.node(Root).device().clock().now(field.resident(Root).local())) + 180'000;
    hit(later);
    require(field.order().counted(77) == 0, "a hit to come");
    field.pass(61'000ms);
    hit(later);
    require(field.order().counted(77) == 1 && field.hp(Root) == 299, "but not for ever");
    hit(0xf000'0000, 2);
    require(field.order().counted(77) == 2 && field.show({Root}, 298), "a hit from the future");
    require(change({{Operation::Set, 0, 50}}), "a set");
    require(field.show({Root, Wing, East, Late}, 50) && field.hp(West) == 200, "shows where it is heard");
    field.pass(3000ms);
    require(shown(), "and is warned of");

    field.place(West, 0);
    require(field.show({Root, West, Wing, East, Late}, 50), "a hit from before it no longer matters");
    require(!change({{Operation::Set, 0, 1001}}) && !change({{Operation::Add, 1, 5}}) && !change({}) &&
                !change({{Operation::Raise, 0, 5}}) && !change(Parts(tet::shared::Write::max_parts + 1, {Operation::Add, 0, 1})),
            "what is no change of the game's values is refused");

    require(change({{Operation::Add, 0, 250}}), "an add");
    field.restart(Root);
    require(field.show({Root, West, Wing, East, Late}, 300), "counts once, also by a root that restarts");
    field.pass(3000ms);
    require(!shown(), "and the warning goes");
}

/// `package`, which has no invariants and no schedule, with an invariant over the shared value.
std::vector<std::uint8_t> with_invariant(std::vector<std::uint8_t> package) {
    const std::string code = R"(({ names: ["a hundred left"], shared: ["hp"],
        classes: [{ name: "altar", fields: [] }, { name: "shrine", fields: [] }, { name: "game", fields: [] }],
        check: function (game) { return game.game[0].state.hp >= 100 ? [] : [[0, false]]; } }))";
    // The package ends with the invariants' empty str32, the schedule's step count, 0, and the late events' count, 0.
    require(package.size() >= 6 && package.back() == 0 && package[package.size() - 2] == 0,
            "the package has no schedule and no late setting");
    package.resize(package.size() - 6);

    for (unsigned i = 0; i < 4; ++i)
        package.push_back(static_cast<std::uint8_t>(code.size() >> 8 * i));

    package.insert(package.end(), code.begin(), code.end());
    package.push_back(0);
    package.push_back(0);
    return package;
}

/// Everyone wanders and plays for two minutes; at the end the bar is what the hits and heals make in the order they were
/// made. Only then: a device that reboots alone, or a root, has a wrong clock, so each reboots with another in reach.
void scramble(Field& field) {
    std::mt19937 random(7);
    std::array<std::uint16_t, Count> made{};
    auto truth = field.hp(Root);

    for (std::size_t i = West; i < Count; ++i)
        made[i] = field.held(i).heard(mac(i));

    for (int step = 0; step < 240; ++step) {
        const auto i = West + random() % (Count - West);

        if (random() % 4 == 0)
            field.place(i, 1000.0 * (random() % 3));

        if (random() % 60 == 0) {
            const auto cut = random() % Count;
            field.place(cut == Root ? West : cut, 0);
            field.pass(3000ms);
            field.restart(cut);
            field.pass(3000ms);
        }

        if (field.input(i, i == East ? "heal" : "hit")) {
            ++made[i];
            truth = std::clamp(truth + (i == East ? 100 : -100), 0, 1000);
        }

        field.pass(500ms);
    }

    for (std::size_t i = West; i < Count; ++i)
        field.place(i, 0);

    field.pass(20'000ms);
    require(field.show({Root, West, Wing, East, Late}, truth), "everyone converges on what happened");

    for (std::size_t i = West; i < Count; ++i) {
        require(field.order().counted(mac(i)) == made[i] && field.held(i).heard(mac(i)) == made[i],
                "with no write lost or made up");

        for (int waited = 0; waited < 10 && field.held(i).writes(); ++waited)
            field.pass(1000ms);

        require(field.held(i).writes() == 0, "all counted");
    }

    // Records wait for shared writes, but not in a pause.
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.pause(local); });

    for (int waited = 0; waited < 60 && !(field.agreed(West) && field.agreed(East)); ++waited)
        field.pass(1000ms);

    require(field.agreed(West) && field.agreed(East), "and the root has the events");
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
    field.pass(3000ms);
}

/// The root's own event changes the value, once, also if it loses power right after.
void revive(Field& field) {
    require(!field.input(Root, "revive") || field.hp(Root) == 1000, "the dead alone are revived");

    while (field.hp(Root) > 0) {
        field.input(West, "hit");
        field.pass(1000ms);
    }

    require(field.show({Root, West, Wing, East, Late}, 0), "killed");
    require(!field.input(West, "hit"), "a dead boss is not hit");

    // Power is cut at each write of it in turn, so first at one that has the event journaled and its change not.
    for (int cut = 0; field.hp(Root) == 0; ++cut) {
        require(cut < 20, "revived");
        field.resident(Root).journal.writes_until_failure = cut;
        field.input(Root, "revive");
        field.resident(Root).journal.writes_until_failure = -1;
        field.restart(Root);
        field.pass(500ms);
    }

    require(field.show({Root, West, Wing, East, Late}, 1000), "everywhere");
    field.pass(3000ms);
    field.inputs(West, "hit", 1);
    field.restart(Root);
    require(field.show({Root, West, Wing, East, Late}, 900), "and once");
}

/// The boss is killed twice by two groups apart, and healed in time by a third that the root hears last.
void conflicts(Field& field) {
    using Lines = std::vector<std::pair<std::size_t, int>>;
    const auto order = [&]() -> tet::shared::Order& { return *field.node(Root).partial()->root()->order(); };
    std::uint32_t start = 0;

    // Each conflict since then, as whose event it is and which.
    const auto lines = [&] {
        Lines out;
        order().conflicts([&](tet::DeviceId id, const tet::shared::Entry& entry) {
            if (entry.when >= start)
                out.emplace_back(id - mac(0), entry.event);
        });
        return out;
    };
    const auto heard = [&](std::size_t i) {
        for (int waited = 0; waited < 180 && !field.agreed(i); ++waited)
            field.pass(1000ms);

        require(field.agreed(i), "the root has its records");
    };

    for (const auto i : {West, Wing, East})
        heard(i);

    // Until everyone has heard the start the root gave after its restart: a third of the frames are lost.
    field.pass(1000ms);
    const auto before = order().conflicts();
    require(field.show({Root, West, Wing, East, Late}, 900), "a boss of 900");
    field.place(Wing, 1000);
    field.place(East, 2000);
    field.inputs(West, "hit", 9);
    require(field.show({Root, West}, 0), "killed at home");
    order().conflicts([&](tet::DeviceId, const tet::shared::Entry& entry) { start = std::max(start, entry.when + 1); });
    field.inputs(East, "heal", 3);
    require(field.hp(East) == 1000, "not where they do not know");
    field.pass(2000ms);
    require(field.hp(Wing) == 900, "nor here");
    field.inputs(Wing, "hit", 1);
    field.pass(1000ms);
    require(field.input(Root, "revive"), "revived by the organizer");
    field.place(Wing, 0);
    heard(Wing);
    heard(West);
    require(lines() == Lines{{Wing, 1}} && order().conflicts() == before + 1, "a hit of a dead boss");
    require(field.node(Root).warning().find("conflicts: " + std::to_string(before + 1)) != std::string::npos, "is warned of");
    require(field.show({Root, West, Wing}, 1000), "and all the same counts");

    field.restart(Root);
    require(lines() == Lines{{Wing, 1}}, "a restarted root has it too");

    // The heals come home: the boss lived when it was hit, and when it was revived.
    field.place(East, 0);
    require(field.show({Root, West, Wing, East}, 1000), "all together");

    for (int waited = 0; waited < 60 && lines() != Lines{{Root, 1}}; ++waited)
        field.pass(1000ms);

    require(lines() == Lines{{Root, 1}}, "a root's event no longer follows, the hit does");

    std::uint32_t when = 0;
    order().conflicts([&](tet::DeviceId, const tet::shared::Entry& entry) { when = entry.when; });
    field.act(Root, [&](tet::test::Node& n, std::uint64_t local) {
        n.decide(mac(Root), when, tet::shared::Decision::Apply, local);
    });
    require(field.show({Root, West, Wing, East}, 200) && lines() == Lines{{Root, 1}}, "its merge takes the revival back");
    field.restart(Root);
    require(field.show({Root, West, Wing, East}, 200), "for good");
    field.act(Root, [&](tet::test::Node& n, std::uint64_t local) {
        n.decide(mac(Root), when, tet::shared::Decision::Dismiss, local);
        bool refused = false;

        try {
            n.decide(mac(Root), 1, tet::shared::Decision::Dismiss, local);
        } catch (const std::invalid_argument&) {
            refused = true;
        }

        require(refused, "there is no such conflict");
    });
    require(lines().empty(), "dismissed");
    field.restart(Root);
    require(lines().empty() && field.show({Root, West, Wing, East}, 1000), "for good");
}

/// What the root's console answers to `conflicts` and `line`, and prints.
std::string conflicts_console(Field& field, const std::string& line) {
    std::string out;
    field.act(Root, [&](tet::test::Node& n, std::uint64_t local) {
        std::string printed;
        const auto print = [&](const char* format, auto... values) {
            char text[256];
            std::snprintf(text, sizeof text, format, values...);
            printed += text;
        };
        std::string answer;

        try {
            tet::Words words(line);
            answer = std::to_string(corrections_console::conflicts(n, words, local, print));
        } catch (const std::exception& error) {
            answer = error.what();
        }

        out = printed + answer;
    });
    return out;
}

/// East mends and nurses a boss that the organizer had healed already. What was not called for is undone, once and
/// everywhere, also where the root reboots in between and where devices are away; a hit heard still later calls for it.
void merges(Field& field) {
    using Operation = tet::shared::Operation;
    const auto order = [&]() -> tet::shared::Order& { return *field.node(Root).partial()->root()->order(); };
    const auto change = [&](Operation operation, int amount) {
        field.act(Root, [&](tet::test::Node& n, std::uint64_t local) {
            n.change(std::vector<tet::shared::Part>{{operation, 0, amount}}, local);
        });
        field.pass(1000ms);
    };
    std::uint32_t start = 0;
    std::uint32_t mended = 0, nursed = 0;

    // What became of East's events, by their numbers.
    const auto state = [&] {
        std::string out;
        order().conflicts([&](tet::DeviceId id, const tet::shared::Entry& entry) {
            if (id != mac(East) || entry.when < start)
                return;

            out += std::to_string(entry.event) + (!entry.merged ? " open " : entry.failed ? " merged " : " unneeded ");

            (entry.event == 2 ? mended : nursed) = entry.when;
        });
        return out;
    };
    const auto reach = [&](const std::string& expected) {
        for (int waited = 0; waited < 300 && state() != expected; ++waited)
            field.pass(1000ms);

        if (state() != expected)
            std::cerr << "East's: " << state() << '\n';

        return state() == expected;
    };
    field.act(Root, [&](tet::test::Node&, std::uint64_t local) { start = field.node(Root).device().session_time(local); });
    change(Operation::Set, 450);
    require(field.show({Root, West, Wing, East, Late}, 450), "the boss at 450");
    field.pass(3000ms);

    // Everyone but West goes away, apart. Late hits it first, which is heard last.
    field.place(Wing, 1000);
    field.place(East, 2000);
    field.place(Late, 3000);
    field.inputs(Late, "hit", 1);
    require(field.show({Late}, 350), "a hit");
    change(Operation::Add, 100);
    require(field.show({Root, West}, 550), "healed at home");
    field.inputs(East, "mend", 1);
    require(field.hp(East) == 550, "mended");
    field.pass(2000ms);

    field.place(East, 0);
    require(field.show({Root, West, East}, 650), "both, at first");
    field.restart(Root);
    require(reach("2 open ") && field.hp(Root) == 650, "a conflict");
    require(order().conflicts(tet::shared::Application::Auto) == 1, "of the game's own");

    // The organizer pauses to end the game; what the game merges by itself it still does, after two minutes.
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.pause(local); });
    require(reach("2 merged "), "which it merges");
    field.act(Root, [&](tet::test::Node& n, std::uint64_t local) {
        require(n.device().session_time(local) >= mended + 120'000, "two minutes later");
        n.start(local);
    });
    require(field.show({Root, West, East}, 550), "everywhere");
    const auto number = order().number();
    field.restart(Root);
    require(field.show({Root, West, East}, 550) && state() == "2 merged " && order().number() == number, "also after a reboot");

    // A device that was away takes it, and one that brings an earlier hit undoes it: 450 - 100 + 100 was not too much.
    field.place(Wing, 0);
    require(field.show({Root, Wing}, 550), "also who was away");
    field.place(Late, 0);
    require(field.show({Root, West, Wing, East, Late}, 550) && reach(""), "the mending was called for, as hit by then");

    // By the organizer's hand, with a reboot right after each decision.
    change(Operation::Set, 450);
    require(field.show({Root, West, Wing, East, Late}, 450), "again");
    field.pass(3000ms);
    field.place(East, 2000);
    field.place(Wing, 1000);
    change(Operation::Add, 100);
    field.inputs(East, "nurse", 1);
    field.pass(2000ms);
    field.place(East, 0);
    require(reach("3 open ") && field.show({Root, West, East}, 650), "a conflict");
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.change("drop", 7, local); });
    field.pass(10'000ms);
    require(order().conflicts(tet::shared::Application::ManualLowSeverity) == 1, "which is not warned of");
    const auto event = "020000000004 " + std::to_string(nursed);
    const auto list = conflicts_console(field, "");
    const auto at = list.find("TET CONFLICT " + event + " ");
    const auto tail = " 1 3 0 atMost 500 low merge open 0:551\n";
    require(at != std::string::npos && list.find(tail, at) < list.find('\n', at), "the console lists it");
    require(conflicts_console(field, "apply 020000000004 1").starts_with("no conflict"), "it is told apart by its time");

    for (const auto& odd : {"apply xyz 5"s, "apply"s, "undo "s + event, "apply "s + event + " 5", "apply 02000000000x "s + std::to_string(nursed)})
        require(conflicts_console(field, odd).starts_with("conflicts takes"), "what makes no sense is refused");

    require(state() == "3 open ", "and changes nothing");
    const auto open = order().conflicts();
    require(conflicts_console(field, "apply " + event) == std::to_string(open - 1), "applied by hand");
    field.restart(Root);
    require(field.show({Root, West, East}, 551) && state() == "3 merged ", "applied, by the param as it was when East nursed");
    field.restart(East);
    field.place(Wing, 0);
    require(field.show({Root, West, Wing, East}, 551), "once");
    require(conflicts_console(field, "dismiss " + event) == std::to_string(open - 1), "dismissed");
    field.restart(Root);
    require(field.show({Root, West, Wing, East, Late}, 650) && state().empty(), "and taken back");
}

/// Wing spares a boss that by then had fewer hit points than it knew: that would have killed it, so it is taken back.
void spares(Field& field) {
    const auto change = [&](tet::shared::Operation operation, int amount) {
        field.act(Root, [&](tet::test::Node& n, std::uint64_t local) {
            n.change(std::vector<tet::shared::Part>{{operation, 0, amount}}, local);
        });
    };
    change(tet::shared::Operation::Set, 350);
    require(field.show({Root, West, Wing, East, Late}, 350), "a hurt boss");
    field.place(Wing, 1000);
    change(tet::shared::Operation::Add, -150);
    field.pass(1000ms);
    field.inputs(Wing, "spare", 2);
    require(field.hp(Wing) == 150, "spared twice, by what it knows");
    field.place(Wing, 0);
    require(field.show({Root, Wing}, 0), "killed by the second");
    field.restart(Root);

    for (int waited = 0; waited < 200 && field.hp(Root) != 100; ++waited)
        field.pass(1000ms);

    require(field.show({Root, West, Wing, East, Late}, 100), "which is taken back, the first is not");
    field.restart(Wing);
    field.restart(Root);
    require(field.show({Root, West, Wing, East, Late}, 100), "for good");
}

/// A host's visit, as the root hears of it, is no conflict of the event before it.
void visit(Field& field) {
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) {
        n.change(std::vector<tet::shared::Part>{{tet::shared::Operation::Set, 0, 100}}, local);
    });
    require(field.show({Root, West}, 100), "a boss of 100");
    field.pass(2000ms);
    field.inputs(West, "hit", 1);

    for (int waited = 0; waited < 180 && !field.agreed(West); ++waited)
        field.pass(1000ms);

    auto& session = *field.node(Root).partial();
    const auto before = session.root()->order()->conflicts();
    const auto& device = *session.views()->device(mac(West));
    const std::vector<std::uint8_t> state(session.views()->loaded(device.class_index)->state_bytes());
    tet::partial::LocalRecords::Bytes bytes;
    const auto record = tet::partial::LocalRecords::encode(
        tet::partial::LocalRecords::Visit{.card = 0x030000000099,
                                          .class_index = static_cast<std::uint8_t>(device.class_index),
                                          .number = 1,
                                          .state = state},
        bytes);
    const auto admitted = device.admitted;
    std::vector<std::uint8_t> frame(400);
    bricks::tet::bayou::detail::PacketWriter out(frame);
    out.byte(0xc1);
    out.number(static_cast<std::uint32_t>(field.node(Root).device().state().session));
    out.value(mac(West), 6);
    out.number(device.owner);
    out.number(admitted + 1);
    out.byte(1);
    out.number(static_cast<std::uint32_t>(record.size()));

    for (const auto byte : record)
        out.byte(byte);

    frame.resize(out.size());
    field.act(Root, [&](tet::test::Node& n, std::uint64_t local) { n.receive(mac(West), frame, local); });
    require(device.admitted == admitted + 1 && session.root()->order()->conflicts() == before, "it made no test");
}

/// A device whose clock is a little ahead of the root's kills the boss: that is no conflict.
void ahead(Field& field) {
    const auto before = field.node(Root).partial()->root()->order()->conflicts();
    field.act(Root, [](tet::test::Node& n, std::uint64_t local) {
        n.change(std::vector<tet::shared::Part>{{tet::shared::Operation::Set, 0, 100}}, local);
    });
    require(field.show({Root, West}, 100), "a boss of 100");
    field.pass(2000ms);
    field.resident(West).skew += 400;
    require(field.input(West, "hit") && field.show({Root, West}, 0), "killed");

    for (int waited = 0; waited < 180 && !field.agreed(West); ++waited)
        field.pass(1000ms);

    require(field.agreed(West) && field.node(Root).partial()->root()->order()->conflicts() == before, "in time");

    const auto& root = *field.node(Root).partial();
    require(root.views()->device(mac(West))->written == root.root()->order()->counted(mac(West)), "its records tell what it wrote last");
}

/// What a device showed at `local`.
struct Seen {
    std::uint64_t number, local;
    bool sure; ///< It had the time, and the game ran.
    std::uint32_t seq, session, game;
};

/// What an input changed.
struct Made {
    std::uint32_t when;
    std::size_t device;
    int change;
};

/**
 * Everyone wanders, plays, reboots and is off for a while, at random; the root too. What the game clock promises
 * (docs/sessions.md) holds all the time: the session clock never steps back, game time steps back only
 * with a command, and it does not jump where the time is known. When all have met, all have one clock and one value,
 * that of every write once and in order. Then a new session begins, with a clock of its own.
 */
void clocks(const std::vector<std::uint8_t>& package, unsigned seed) {
    const auto sure = [seed](bool condition, const char* message, std::source_location where = std::source_location::current()) {
        if (!condition)
            std::cerr << "seed " << seed << '\n';

        require(condition, message, where);
    };
    Field field(package);
    field.place(Late, 0);
    field.pass(6000ms);
    std::mt19937 random(seed);

    for (int run = 0; run < 2; ++run) {
        std::array<std::optional<Seen>, Count> seen;
        std::array<std::uint16_t, Count> count{};
        std::array<std::uint32_t, Count> last{};
        std::vector<Made> made;
        int reboots = 0;

        const auto look = [&](std::size_t i) {
            const auto& device = field.node(i).device();
            const auto local = field.resident(i).local();
            const Seen now{.number = device.state().session,
                           .local = local,
                           .sure = device.clock()._synchronized && device.state().timeline.running(),
                           .seq = static_cast<std::uint32_t>(device.state().seq),
                           .session = device.session_time(local),
                           .game = device.game_time(local)};

            if (seen[i] && seen[i]->number == now.number && seen[i]->local <= now.local) {
                sure(now.session + 1000 >= seen[i]->session, "the clock steps back");
                sure(now.seq != seen[i]->seq || now.game + 1000 >= seen[i]->game, "game time steps back");
                sure(!now.sure || !seen[i]->sure || now.game <= seen[i]->game + (now.local - seen[i]->local) + 2000,
                     "game time jumps");
            }

            seen[i] = now;
        };
        const auto boot = [&](std::size_t i) {
            field.resident(i).off = false;
            field.restart(i);
            seen[i].reset();
        };

        for (int step = 0; step < 240; ++step) {
            const auto i = random() % Count;

            if (i != Root && random() % 4 == 0)
                field.place(i, 1000.0 * (random() % 3));

            // The root is off while all others go on elsewhere, then starts again with one who was off too.
            if (random() % 60 == 0 && !field.resident(Root).off && reboots < 4) {
                ++reboots;
                const auto with = 1 + random() % (Count - 1);
                field.resident(Root).off = true;

                for (std::size_t k = West; k < Count; ++k)
                    field.place(k, 1000.0 * (1 + random() % 2));

                field.resident(with).off = true;
                field.pass(40'000ms);
                field.place(with, 0);
                boot(with);
                boot(Root);
            }

            if (field.resident(i).off ? random() % 4 == 0 : random() % 30 == 0 && (i != Root || ++reboots <= 4)) {
                field.resident(i).off = !field.resident(i).off && random() % 2;

                if (!field.resident(i).off)
                    boot(i);
            }

            if (i != Root && !field.resident(i).off && field.node(i).device().state().session == field.node(Root).device().state().session) {
                // A reboot may step the clock back a few seconds, not below the last write.
                const auto when = std::max(last[i], field.node(i).device().session_time(field.resident(i).local() + 5));

                if (field.input(i, i == East ? "heal" : "hit")) {
                    ++count[i];
                    last[i] = when;
                    made.push_back({when, i, i == East ? 100 : -100});
                }
            }

            field.pass(random() % 40 ? 500ms : 30'000ms);

            for (std::size_t k = 0; k < Count; ++k) {
                if (!field.resident(k).off)
                    look(k);
            }
        }

        for (std::size_t i = 0; i < Count; ++i) {
            field.place(i, 0);

            if (field.resident(i).off)
                boot(i);
        }

        field.pass(90'000ms);
        std::ranges::sort(made, {}, [](const Made& item) { return std::pair(item.when, item.device); });
        int hp = 1000;

        for (const auto& item : made)
            hp = std::clamp(hp + item.change, 0, 1000);

        sure(field.show({Root, West, Wing, East, Late}, hp), "one value, of everything in order");

        for (std::size_t i = West; i < Count; ++i) {
            sure(std::abs(field.apart(i)) < 1000 && field.node(i).device().clock()._synchronized, "one clock");
            sure(field.order().counted(mac(i)) == count[i], "every write once");
        }

        // The next session, by a root with an earlier clock than one has who is away and hears of it late.
        field.place(East, 1000);
        field.resident(Root).off = true;
        field.pass(30'000ms);

        for (const auto i : {West, Wing, Late})
            field.resident(i).off = true;

        for (const auto i : {Root, West, Wing, Late})
            boot(i);

        field.pass(6000ms);
        const auto root = [&] {
            return field.node(Root).device().clock().now(field.resident(Root).local());
        };
        field.act(Root, [&](tet::test::Node& n, std::uint64_t local) { n.create_session(field.setup, local); });
        field.pass(6000ms);
        field.act(Root, [](tet::test::Node& n, std::uint64_t local) { n.start(local); });
        field.place(East, 0);
        field.pass(10'000ms);
        sure(root() > 16'000 && root() < 17'000, "a session begins with a clock of its own");
    }
}

/// The console's `correct` and `label` take only well-formed words: a malformed pair, a number out of range or garbage
/// after one refuses the whole command, where they used to keep what came before and answer OK.
void console_parsing() {
    struct Recorder {
        std::vector<tet::partial::Correction::Write> writes{};
        std::optional<tet::bayou::CardLabel> labelled{};

        std::vector<tet::partial::Invariants::Violation> preview(std::uint64_t, const std::vector<tet::partial::Correction::Write>&,
                                                                 std::uint64_t) const {
            return {};
        }

        std::uint64_t correct(std::uint64_t, const std::vector<tet::partial::Correction::Write>& given, std::uint64_t) {
            writes = given;
            return 1;
        }

        void label(std::optional<tet::bayou::CardLabel> label) {
            labelled = label;
        }
    };

    const auto quiet = [](const char*, auto...) { return 0; };
    const auto correct = [&](const char* line) {
        Recorder node;
        tet::Words words(line);
        corrections_console::correct(node, 1, words, 0, quiet);
        return node.writes;
    };
    const auto refused = [&](auto&& run) {
        try {
            run();
        } catch (const std::runtime_error&) {
            return true;
        }

        return false;
    };

    require(correct("3 5 0x10:2 7") == std::vector<tet::partial::Correction::Write>{{.code = 3, .value = 5},
                                                                                {.code = 16, .key = 2, .value = 7}},
            "codes decimal or 0x, values decimal");

    for (const auto* line : {"3 5 7 -2", "3 5 7 x", "3 5 7", "3 5 7 99999999999999999999", "3abc 5", "3:x 5", "3 0x5"})
        require(refused([&] { correct(line); }), line);

    Recorder node;
    tet::Words labelled("2 300");
    corrections_console::label(node, labelled);
    require(node.labelled == tet::bayou::CardLabel{.colour = 2, .marking = 300}, "a label");

    for (const auto* line : {"300 7", "2 70000", "2", "x 7", "2 7x"}) {
        tet::Words words(line);
        require(refused([&] { corrections_console::label(node, words); }), line);
    }

    tet::Words off("off");
    corrections_console::label(node, off);
    require(!node.labelled, "label off");
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: shared_schwi_tests <bayou-js-dir>");
    console_parsing();
    const auto package = with_invariant(read_package(argv[1], "raid-boss"));
    Field field(package);
    two_groups(field);
    reboots(field);
    pause(field);
    set_in_pause(field);
    late(field);
    organizer(field);
    alone(field);
    scramble(field);
    revive(field);
    conflicts(field);
    go_between(field, false);
    go_between(field, true);
    ahead(field);
    merges(field);
    spares(field);
    switched_on(field);
    visit(field);

    for (unsigned seed = 1; seed <= 6; ++seed)
        clocks(package, seed);

    std::cout << "Shared values over the radio passed\n";
}
