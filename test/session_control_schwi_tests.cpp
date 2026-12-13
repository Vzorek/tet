#include "bricks/tet/device.hpp"
#include "support/schwi_common.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <vector>

namespace {
using namespace bricks::tet::test;
using bricks::tet::Airtime;
using bricks::tet::Device;

constexpr std::uint64_t game = 7;
constexpr std::uint64_t poll_ms = 20; ///< The firmware loop period.
constexpr std::uint64_t trials = 5;

struct Poll {};
struct Restart {};
struct Wipe {};
struct Load {};
struct Toggle {};

/// One resident: Device over real Chronicler partitions, disnet's mesh and Schwi, with receiver-side loss.
struct Resident {
    std::uint8_t id;
    bool is_root;
    esp_partition_t journal{8 * 4096};
    MeshNetwork network;
    std::mt19937_64 random;
    std::unique_ptr<Device> device;
    std::unique_ptr<Airtime> airtime;
    double loss = 0.0;
    std::uint64_t now = 0;
    std::size_t pushed = 0;
    std::size_t nearby = 0;
    std::size_t whole = 0; ///< Whole registers sent to neighbours.
    std::vector<std::uint64_t> reached; ///< When this resident first held each command sequence.
    std::optional<std::uint64_t> booted;
    std::optional<std::uint64_t> clock_at; ///< When the clock was first known after the last boot.

    Resident(std::uint8_t index, bool root)
        : id(index), is_root(root), network(mac(), [this] { return local(); }), random(1000 + index) {
        network.receive = [this](const bricks::disnet::mesh::Received& message) {
            if (device)
                device->receive(message.payload, local());

            observe();
        };
    }

    /// A frame Schwi delivered from resident `from`, unless it is lost.
    void heard(std::size_t from, const std::vector<std::byte>& frame) {
        if (std::uniform_real_distribution<>(0.0, 1.0)(random) >= loss)
            network.heard(0x100 + from, frame);
    }

    std::uint64_t mac() const {
        return 0x100 + id;
    }

    /// Since its boot, as a device's clock.
    std::uint64_t local() const {
        return now - booted.value_or(now);
    }

    void bind(bricks::schwi::Context& context) {
        network.bind(context);
        now = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(context.now().time_since_epoch()).count());
    }

    void boot() {
        airtime.reset();
        device = std::make_unique<Device>(
            &journal, mac(), MeshNetwork::payload_bytes, is_root, [this] { return random(); }, [](const bricks::tet::Register&) {});
        airtime = std::make_unique<Airtime>(MeshNetwork::payload_bytes);
        airtime->attach(device->commands(), Airtime::Priority::Command);
        airtime->attach(device->neighbours(), Airtime::Priority::Register);
        airtime->send = [this](const bricks::disnet::mesh::SendOptions& options,
                               std::span<const std::uint8_t> payload) {
            require(payload.size() <= MeshNetwork::payload_bytes, "a register fits one packet");
            ++(options.kind == bricks::disnet::mesh::Kind::Neighborhood ? nearby : pushed);
            whole += options.kind == bricks::disnet::mesh::Kind::Neighborhood &&
                     payload[0] == bricks::tet::detail::register_magic;
            return network.send(options, payload);
        };
        airtime->writable = [this](std::uint8_t priority) { return network.writable(priority); };
        booted = now;
        clock_at.reset();
        observe();
    }

    /// Erase storage and boot, as a reflashed or replaced board.
    void wipe() {
        airtime.reset();
        device.reset();
        journal = esp_partition_t{8 * 4096};
        reached.clear();
        boot();
    }

    void observe() {
        if (!device)
            return;

        while (reached.size() <= device->state().seq)
            reached.push_back(now);

        if (!clock_at && device->clock()._synchronized)
            clock_at = now;
    }

    void poll() {
        if (!booted)
            boot();

        device->poll(local());
        airtime->poll(local());
        observe();
    }

    /// A root command, pushed at once.
    template <class Command> void command(Command&& run) {
        run(*device);
        airtime->poll(local());
        observe();
    }
};

using Handle = bricks::schwi::TypedDeviceHandle<std::unique_ptr<Resident>>;

template <class Event, class Act> auto on_resident(Act act) {
    return bricks::schwi::on<Event>(
        [act](bricks::schwi::Context& context, std::unique_ptr<Resident>& resident, const Event&) {
            resident->bind(context);
            act(context, *resident);
        });
}

/// Residents placed by the caller; the radio reaches 6 distance units. Resident 0 is the root.
class Field {
  public:
    explicit Field(std::size_t count, double loss = 0.0)
        : m_simulation({.radio = {.rssi_from_distance = [](double distance) { return -30.0 - distance; },
                                  .reachability_threshold = -36.0,
                                  .delivery_delay = std::chrono::milliseconds(2)}}) {
        const auto device = m_simulation.add_device_class(
            [next = std::uint8_t{0}]() mutable {
                const auto index = next++;
                return std::make_unique<Resident>(index, index == 0);
            },
            on_resident<Poll>([](bricks::schwi::Context& context, Resident& resident) {
                resident.poll();
                context.after(std::chrono::milliseconds(poll_ms), context.self(), Poll{});
            }),
            on_resident<Restart>([](bricks::schwi::Context&, Resident& resident) { resident.boot(); }),
            on_resident<Wipe>([](bricks::schwi::Context&, Resident& resident) { resident.wipe(); }),
            on_resident<Load>([](bricks::schwi::Context&, Resident& resident) {
                resident.command([&](Device& device) { device.begin_session(game, 1, 0, bricks::tet::RootType::Partial, resident.local()); });
            }),
            on_resident<Toggle>([](bricks::schwi::Context&, Resident& resident) {
                resident.command([&](Device& device) {
                    if (device.active())
                        device.pause(resident.local());
                    else
                        device.start(resident.local());
                });
            }),
            bricks::schwi::on<bricks::schwi::PacketReceived>([](bricks::schwi::Context& context,
                                                                std::unique_ptr<Resident>& resident,
                                                                const bricks::schwi::PacketReceived& event) {
                resident->bind(context);
                resident->heard(event.source.value, event.payload);
            }));

        for (std::size_t i = 0; i < count; ++i) {
            m_nodes.push_back(m_simulation.add_device(device));
            resident(i).loss = loss;
            at(1 + (i * 7919) % 2'000, i, Poll{});
        }
    }

    template <class Event> void at(std::uint64_t ms, std::size_t index, Event event) {
        m_simulation.at(std::chrono::milliseconds(ms), m_nodes[index], std::move(event));
    }

    void run(std::uint64_t ms) {
        m_simulation.run_until(bricks::schwi::Simulation::TimePoint{std::chrono::milliseconds(ms)});
    }

    Resident& resident(std::size_t index) {
        return *m_simulation.state(m_nodes[index]);
    }

    void place(std::size_t index, double x, double y = 0.0) {
        m_simulation.set_position(m_nodes[index], {.x = x, .y = y});
    }

    std::size_t size() const {
        return m_nodes.size();
    }

    std::size_t sent() {
        std::size_t out = 0;

        for (std::size_t i = 0; i < size(); ++i)
            out += resident(i).pushed + resident(i).nearby;

        return out;
    }

    std::size_t whole() {
        std::size_t out = 0;

        for (std::size_t i = 0; i < size(); ++i)
            out += resident(i).whole;

        return out;
    }

    /// How long after a command the last resident first held its sequence.
    std::uint64_t spread(std::uint64_t seq, std::uint64_t command_ms) {
        std::uint64_t out = 0;

        for (std::size_t i = 0; i < size(); ++i) {
            const auto& reached = resident(i).reached;
            require(reached.size() > seq, "every resident receives the command");
            out = std::max(out, reached[seq] - command_ms);
        }

        return out;
    }

  private:
    bricks::schwi::Simulation m_simulation;
    std::vector<Handle> m_nodes;
};

/// The root loads a session at 100 ms and starts it at 200 ms: sequences 1 and 2.
void begin(Field& field) {
    field.at(100, 0, Load{});
    field.at(200, 0, Toggle{});
}

/// Restarts at random times give the residents unrelated phases, instead of the order of the first wave.
void scatter(Field& field, std::uint64_t from_ms) {
    std::mt19937_64 random(42);

    for (std::size_t i = 1; i < field.size(); ++i)
        field.at(from_ms + random() % 2'000, i, Restart{});
}

/// A time within the 2 s period that differs between trials.
std::uint64_t offset(std::uint64_t trial) {
    return (trial * 433 + 777) % 2'000;
}

struct Latency {
    std::uint64_t worst = 0;
    double mean = 0.0;

    void add(std::uint64_t ms, std::size_t samples) {
        worst = std::max(worst, ms);
        mean += static_cast<double>(ms) / static_cast<double>(samples);
    }

    void report(const char* name, double loss) const {
        std::cout << name << " loss=" << loss << ": worst " << worst << " ms, mean " << mean << " ms\n";
    }
};

/// Register summaries per second sent by agreeing, fully connected residents: the higher of two minutes, from
/// 10 s to 70 s and from 70 s to 130 s, so that a rate creeping up would show.
double agreeing_rate(std::size_t count, double loss) {
    Field field(count, loss);

    for (std::size_t i = 0; i < count; ++i)
        field.place(i, static_cast<double>(i) * 0.25);

    begin(field);
    field.run(10'000);

    const auto start = field.sent();
    field.run(70'000);

    const auto middle = field.sent();
    const auto whole = field.whole();
    field.run(130'000);
    require(field.whole() == whole, "agreeing residents send summaries, never the whole register");

    for (std::size_t i = 0; i < count; ++i)
        require(field.resident(i).device->state().seq == 2 && field.resident(i).device->clock()._synchronized,
                "agreeing residents hold the register and the clock");

    const auto first = static_cast<double>(middle - start) / 60.0;
    const auto second = static_cast<double>(field.sent() - middle) / 60.0;
    std::cout << "agreeing N=" << count << " loss=" << loss << ": " << first << " then " << second << " packets/s\n";
    return std::max(first, second);
}

/// Root commands 30 s apart, after a 20 s settle: when the last resident holds each.
Latency command_latency(Field& field, const char* name, double loss) {
    begin(field);
    scatter(field, 5'000);

    Latency out;

    for (std::uint64_t trial = 0; trial < trials; ++trial) {
        const auto command_ms = 20'000 + trial * 30'000 + offset(trial);
        field.at(command_ms, 0, Toggle{});
        field.run(50'000 + trial * 30'000);
        out.add(field.spread(3 + trial, command_ms), trials);
    }

    out.report(name, loss);
    return out;
}

/// Ten residents in a line, each hearing only its neighbours; the root at one end.
Latency line_latency(double loss) {
    constexpr std::size_t count = 10;
    Field field(count, loss);

    for (std::size_t i = 0; i < count; ++i)
        field.place(i, static_cast<double>(i) * 5.0);

    return command_latency(field, "line N=10", loss);
}

/// A 5x5 grid, each resident hearing four neighbours; the root in a corner.
Latency grid_latency(double loss) {
    constexpr std::size_t side = 5;
    Field field(side * side, loss);

    for (std::size_t i = 0; i < side * side; ++i)
        field.place(i, static_cast<double>(i % side) * 5.0, static_cast<double>(i / side) * 5.0);

    return command_latency(field, "grid 5x5", loss);
}

/// A cluster of eight; residents that miss two commands while away, then return: when they hold the newest.
Latency rejoin_latency(std::size_t away, double loss) {
    constexpr std::size_t count = 8;
    Field field(count, loss);

    for (std::size_t i = 0; i < count; ++i)
        field.place(i, static_cast<double>(i) * 0.5);

    begin(field);
    scatter(field, 2'500);
    field.run(5'000);

    Latency out;

    for (std::uint64_t trial = 0; trial < trials; ++trial) {
        const auto leave_ms = 5'000 + trial * 20'000;
        const auto return_ms = leave_ms + 10'000 + offset(trial);
        const auto newest = 4 + 2 * trial;

        for (std::size_t i = 0; i < away; ++i)
            field.place(count - 1 - i, 1000.0 + static_cast<double>(i) * 0.5);

        field.at(leave_ms + 2'000, 0, Toggle{});
        field.at(leave_ms + 4'000, 0, Toggle{});
        field.run(return_ms);

        for (std::size_t i = 0; i < away; ++i) {
            require(field.resident(count - 1 - i).device->state().seq == newest - 2,
                    "partitioned residents miss the commands");
            field.place(count - 1 - i, static_cast<double>(count - 1 - i) * 0.5);
        }

        field.run(leave_ms + 20'000);

        for (std::size_t i = 0; i < away; ++i) {
            const auto& reached = field.resident(count - 1 - i).reached;
            require(reached.size() > newest, "a rejoining resident is repaired");
            out.add(reached[newest] - return_ms, trials * away);
        }
    }

    out.report(away == 1 ? "rejoin alone" : "rejoin as a pair", loss);
    return out;
}

/// A resident restarts with its stored register but without a clock: when it knows the time again.
Latency restart_clock_latency(double loss) {
    constexpr std::size_t count = 8;
    Field field(count, loss);

    for (std::size_t i = 0; i < count; ++i)
        field.place(i, static_cast<double>(i) * 0.5);

    begin(field);
    scatter(field, 5'000);

    Latency out;
    auto& resident = field.resident(count - 1);

    for (std::uint64_t trial = 0; trial < trials; ++trial) {
        const auto restart_ms = 20'000 + trial * 10'000 + offset(trial);
        field.at(restart_ms, count - 1, Restart{});
        field.run(30'000 + trial * 10'000);
        require(resident.device->state().seq == 2 && resident.clock_at, "a restarted resident recovers the clock");
        out.add(*resident.clock_at - restart_ms, trials);
    }

    out.report("restart clock", loss);
    return out;
}

/// A resident with erased storage comes into range of agreeing residents: when it holds register and clock.
Latency newcomer_latency(double loss) {
    constexpr std::size_t count = 8;
    Field field(count, loss);

    for (std::size_t i = 0; i < count; ++i)
        field.place(i, static_cast<double>(i) * 0.5);

    begin(field);
    scatter(field, 5'000);

    Latency out;
    auto& resident = field.resident(count - 1);

    for (std::uint64_t trial = 0; trial < trials; ++trial) {
        const auto leave_ms = 20'000 + trial * 10'000;
        const auto arrive_ms = leave_ms + 2'000 + offset(trial);
        field.place(count - 1, 1000.0);
        field.at(leave_ms, count - 1, Wipe{});
        field.run(arrive_ms);
        require(resident.device->state().seq == 0, "a wiped resident holds no register");

        field.place(count - 1, 3.0);
        field.run(leave_ms + 10'000);
        require(resident.reached.size() > 2 && resident.clock_at, "a newcomer obtains register and clock");
        out.add(std::max(resident.reached[2], *resident.clock_at) - arrive_ms, trials);
    }

    out.report("newcomer", loss);
    return out;
}

/// The timeline's room: organizer starts and pauses stop while a root restart's pause, the start after it and one more
/// restart's pause still fit; a root restart still pauses a running session; a full timeline is one datagram.
void timeline_cap() {
    using bricks::tet::RegisterPacket;
    using bricks::tet::Timeline;
    constexpr std::uint64_t step_ms = 2'000'000; // Three varint bytes: every start or pause takes four.

    struct Root {
        esp_partition_t journal{128 * 4096};
        std::mt19937_64 random{7};
        std::unique_ptr<Device> device;
        std::uint64_t now = 0;

        /// Boots and polls until the clock is defined again, which is when a restart pauses a running session.
        void boot() {
            device.reset();
            device = std::make_unique<Device>(
                &journal, 0x100, MeshNetwork::payload_bytes, true, [this] { return random(); }, [](const bricks::tet::Register&) {});
            now = 0;
            device->poll(now);
            now = 2'500;
            device->poll(now);
        }

        /// Organizer starts and pauses until the timeline has `count` boundaries.
        void operate(std::size_t count) {
            while (boundaries() < count)
                toggle();
        }

        void toggle() {
            now += step_ms;

            if (device->active())
                device->pause(now);
            else
                device->start(now);
        }

        /// Why the organizer's next start or pause is refused, or empty if it was made.
        std::string refusal() {
            const auto before = device->state();

            try {
                toggle();
            } catch (const std::exception& error) {
                require(device->state() == before, "a refused command changes nothing");
                return error.what();
            }

            return {};
        }

        std::size_t boundaries() const {
            return device->state().timeline.boundaries();
        }

        std::size_t left() const {
            return Timeline::capacity - device->state().timeline.bytes();
        }
    };

    const std::string full_message = "the timeline is full: too many pauses in one session";
    Root ordinary;
    ordinary.boot();
    ordinary.device->begin_session(game, 1, 0, bricks::tet::RootType::Partial, ordinary.now);

    while (ordinary.refusal().empty())
        ;

    const auto most = ordinary.boundaries();
    require(ordinary.left() >= Timeline::restart_reserve && ordinary.left() < Timeline::restart_reserve + 4,
            "the organizer stops while a restart's three boundaries still fit");
    require(ordinary.refusal() == full_message, "and stays refused");

    // A session the organizer left running at its last start.
    Root restarted;
    restarted.boot();
    restarted.device->begin_session(game, 1, 0, bricks::tet::RootType::Partial, restarted.now);
    const auto last_start = most % 2 == 1 ? most : most - 1;
    restarted.operate(last_start);
    require(restarted.device->active(), "running after the organizer's last start");

    restarted.boot();
    require(restarted.boundaries() == last_start + 1 && !restarted.device->active(),
            "a root restart pauses the session in the kept room");

    // The flag is stored with the register, so another restart while paused keeps it.
    restarted.boot();
    require(restarted.refusal().empty() && restarted.device->active(),
            "the organizer's start after a restart pause takes the kept room");
    require(restarted.refusal() == full_message, "an organizer's pause then is refused");

    restarted.boot();
    require(!restarted.device->active(), "another restart still pauses");
    // Whether the start after it still fits the kept room depends on the bytes left; the pause after it does not.
    const auto start = restarted.refusal();
    require(start.empty() || start == full_message, "the start after it takes the kept room or is refused");
    require(restarted.refusal() == full_message, "after which it needs a new session");

    std::cout << "timeline cap: " << most << " organizer starts and pauses at " << step_ms
              << " ms apart, then a restart's three; " << restarted.left() << " B left\n";
}

/// Session control and the clock save share the device journal: a restarted root resumes its register and dates its
/// restart pause from the last 10 s clock record, which is newer than the register's own record.
void control_and_clock_survive_restart() {
    esp_partition_t journal{8 * 4096};
    std::mt19937_64 random{3};
    const auto boot = [&] {
        auto device = std::make_unique<Device>(
            &journal, 0x100, MeshNetwork::payload_bytes, true, [&] { return random(); }, [](const bricks::tet::Register&) {});
        device->poll(0);
        device->poll(2'500);
        return device;
    };

    auto device = boot();
    device->begin_session(game, 1, 0, bricks::tet::RootType::Partial, 2'500);
    device->start(2'600);

    for (std::uint64_t now = 2'600; now <= 25'000; now += poll_ms)
        device->poll(now);

    // Saved at 2.6 s, 12.6 s and 22.6 s of local time.
    const auto saved = device->clock().now(22'600);
    const auto before = device->state();
    require(before.timeline.running() && saved > 20'000, "the session went on for 22 s");

    device.reset();
    device = boot();
    const auto& after = device->state();
    require(after.session == before.session && after.game == before.game && after.seq == before.seq + 1,
            "the restarted root resumes its session and pauses it");
    require(after.timeline.last_boundary() == saved,
            "the pause is dated to the last clock save, not to the register's own record");

    std::cout << "control and clock survive a restart: pause dated at " << after.timeline.last_boundary() << "\n";
}

/// Admissions are records of their own: a root admits far more devices than one record holds, numbers them in order,
/// and has them all again after a restart.
void many_admissions_survive_restart() {
    constexpr std::uint32_t many = 1000;
    esp_partition_t journal{32 * 4096};
    std::mt19937_64 random{5};
    const auto boot = [&] {
        return std::make_unique<Device>(&journal, 0x100, Router::max_payload_size, true, [&] { return random(); },
                                        [](const bricks::tet::Register&) {});
    };

    auto device = boot();
    device->poll(0);
    device->begin_session(game, 1, 0, bricks::tet::RootType::Partial, 2'500);

    for (std::uint32_t i = 0; i < many; ++i)
        require(device->admit({.id = 0x500000 + i, .class_index = 1, .row = 0}), "admitted");

    device.reset();
    device = boot();
    const auto& admitted = device->state().admitted;
    require(admitted.size() == many && admitted.back().id == 0x500000 + many - 1 && admitted.back().owner == many + 1,
            "every admission is back, with its owner number");
}

/// A journal that refuses session control or the clock save stops input and says so, without throwing; the next session
/// starts on it again.
void full_journal_stops_input() {
    using bricks::tet::RegisterPacket;

    esp_partition_t journal{8 * 4096};
    std::mt19937_64 random{4};
    Device resident(&journal, 0x200, MeshNetwork::payload_bytes, false, [&] { return random(); }, [](const bricks::tet::Register&) {});
    bricks::tet::Register state{.seq = 1, .session = 1, .root = 0x100, .game = game, .timeline = {}};
    state.timeline.toggle(1'000);
    require(resident.receive(bricks::tet::encode(RegisterPacket{.state = state, .time = 2'000}), 0, 0x100) ==
                Device::Receive::Accepted,
            "a running session");
    require(resident.active(), "takes input");

    // Game records a game with a partial root keeps for its session, until the ring has no room.
    std::vector<std::uint8_t> record(200, 1);
    record[0] = 'E';
    std::size_t kept = 0;

    while (resident.journal().append(record))
        ++kept;

    // Then the head sector's last bytes, too few for a clock record.
    for (const std::vector<std::uint8_t> small{'E', 0}; resident.journal().append(small);)
        ++kept;

    resident.poll(100);
    require(resident.full() && !resident.active() && !resident._error.empty(), "the refused clock save stops input");
    std::cout << "full journal after " << kept << " records: " << resident._error << "\n";

    auto pause = state;
    ++pause.seq;
    pause.timeline.toggle(3'000);
    require(resident.receive(bricks::tet::encode(RegisterPacket{.state = pause, .time = 3'000}), 200, 0x100) ==
                    Device::Receive::Rejected &&
                resident.state() == state,
            "a register that cannot be stored does not take effect");

    auto next = bricks::tet::Register{.seq = 3, .session = 3, .root = 0x100, .game = game, .timeline = {}};
    require(resident.receive(bricks::tet::encode(RegisterPacket{.state = next, .time = 4'000}), 300, 0x100) ==
                    Device::Receive::Accepted &&
                resident.state() == next,
            "a new session starts on the full journal");
    require(!resident.full() && resident._error.empty(), "and the journal is usable again");
}

/// What a device told its neighbours of the clock: from a summary, or from the whole register it sends after news.
struct Told {
    std::uint64_t time = 0;
    std::uint64_t latest = 0;
};

std::optional<Told> told(std::span<const std::uint8_t> frame) {
    if (const auto summary = bricks::tet::RegisterSummary::read(frame))
        return Told{.time = summary->time, .latest = summary->latest};

    try {
        const auto packet = bricks::tet::decode_register_packet(frame);
        return Told{.time = packet.time, .latest = packet.latest};
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

/// A device, alone, as it hears registers
/// (docs/sessions.md).
void later_clocks() {
    using bricks::tet::RegisterPacket;

    esp_partition_t journal{8 * 4096};
    std::mt19937_64 random{4};
    Device resident(&journal, 0x200, MeshNetwork::payload_bytes, false, [&] { return random(); }, [](const bricks::tet::Register&) {});
    std::uint64_t now = 600'000; // It is long on.
    bricks::tet::Register state{.seq = 1, .session = 1, .root = 0x100, .game = game, .timeline = {}};

    const auto hear = [&](std::uint64_t time, std::uint64_t latest = 0) {
        resident.receive(bricks::tet::encode(RegisterPacket{.state = state, .time = time, .latest = latest}), now, 0x100);
    };
    const auto clock = [&] { return resident.clock().now(now); };
    // What it tells its neighbours of the clock.
    const auto said = [&](std::uint64_t within) {
        std::vector<std::uint8_t> bytes(MeshNetwork::payload_bytes);

        for (const auto end = now + within; now < end; now += 10) {
            resident.poll(now);

            if (const auto frame = resident.neighbours().poll(now, bytes))
                return told(std::span(bytes).first(frame->bytes));
        }

        return std::optional<Told>{};
    };

    hear(0);
    require(!resident.clock()._synchronized && clock() < 1000, "how long it is on says nothing of the session");
    hear(50'000);
    require(resident.clock()._synchronized && clock() == 50'000, "told the time");
    hear(90'000);
    require(clock() == 50'000, "it keeps its own clock");
    hear(50'000, 50'000);
    const auto frame = said(2000);
    require(frame && frame->time < 60'000 && frame->latest >= 90'000, "and passes a later one on");

    // Among others that know as much it goes quiet, and speaks up to one who does not.
    for (int i = 0; i < 120; ++i) {
        for (int k = 0; k < 3; ++k)
            hear(clock(), clock() + 40'000);

        said(1000);
    }

    require(!said(300), "quiet");
    hear(clock(), clock());
    require(said(300).has_value(), "at once");

    // A new session, at its root's clock; the last session's says nothing any more.
    auto last = state;
    state = {.seq = 2, .session = 2, .root = 0x100, .game = game, .timeline = {}};
    hear(0);
    require(!resident.clock()._synchronized && clock() < 1000, "a new session's clock is not known yet");
    std::swap(state, last);
    hear(70'000);
    require(!resident.clock()._synchronized, "nor by one in the last session");
    std::swap(state, last);
    hear(5000);
    require(resident.clock()._synchronized && clock() == 5000, "only by the new one's");

    // A newer command without the time; one who does not know it does not know the time.
    last = state;
    ++state.seq;
    hear(0);
    require(!resident.clock()._synchronized, "a newer command makes it unsure");
    std::swap(state, last);
    hear(6000);
    require(!resident.clock()._synchronized, "which an older one does not change");
    std::swap(state, last);
    hear(6000);
    require(resident.clock()._synchronized, "but the same one does");
}

/// A device that plays no part passes a later clock on too.
void passed_on() {
    using bricks::tet::RegisterPacket;

    esp_partition_t journal{8 * 4096};
    std::mt19937_64 random{4};
    Device resident(&journal, 0x200, MeshNetwork::payload_bytes, false, [&] { return random(); }, [](const bricks::tet::Register&) {});
    const bricks::tet::Register state{.seq = 1, .session = 1, .root = 0x100, .game = game, .timeline = {}};
    std::uint64_t now = 1000;
    resident.receive(bricks::tet::encode(RegisterPacket{.state = state, .time = 50'000, .latest = 90'000}), now, 0x100);
    std::vector<std::uint8_t> bytes(MeshNetwork::payload_bytes);
    std::optional<Told> said;

    for (; now < 5000 && !said; now += 10) {
        resident.poll(now);

        if (const auto frame = resident.neighbours().poll(now, bytes))
            said = told(std::span(bytes).first(frame->bytes));
    }

    require(said && said->time < 60'000 && said->latest >= 90'000, "by its own clock, with the later one");
}

/// A device whose clock ran further than the root's reboots, and the root comes back with a new command: the device
/// keeps its own clock and passes it on as the latest it knows of, for a restarted root to move there. When the root
/// does not, it slews back toward the root's after a minute, and never steps back.
void too_far_ahead() {
    using bricks::tet::RegisterPacket;

    constexpr std::uint64_t hour = 3'600'000;
    esp_partition_t journal{8 * 4096};
    std::mt19937_64 random{4};
    bricks::tet::Register state{.seq = 1, .session = 1, .root = 0x100, .game = game, .timeline = {}};
    state.timeline.toggle(hour);

    const auto boot = [&] {
        return std::make_unique<Device>(&journal, 0x200, MeshNetwork::payload_bytes, false, [&] { return random(); },
                                        [](const bricks::tet::Register&) {});
    };
    auto resident = boot();
    resident->receive(bricks::tet::encode(RegisterPacket{.state = state, .time = 14 * hour, .latest = 0}), 1000, 0x100);

    for (std::uint64_t now = 1000; now < 30'000; now += 10)
        resident->poll(now);

    resident = boot();
    require(resident->clock().now(0) > 14 * hour, "it goes on from what it saved");
    ++state.seq;
    resident->receive(bricks::tet::encode(RegisterPacket{.state = state, .time = 2 * hour, .latest = 2 * hour}), 1000, 0x100);
    const auto own = resident->clock().now(1000);
    require(!resident->clock()._synchronized && own > 14 * hour, "it keeps its own time, unsure");
    std::vector<std::uint8_t> bytes(MeshNetwork::payload_bytes);
    std::optional<Told> said;

    for (std::uint64_t now = 1000; now < 5000 && !said; now += 10) {
        resident->poll(now);

        if (const auto frame = resident->neighbours().poll(now, bytes))
            said = told(std::span(bytes).first(frame->bytes));
    }

    require(said && said->latest > 14 * hour, "and tells of it as the latest");

    // The root's summaries go on, and the root does not move.
    auto last = resident->clock().now(5000);
    std::uint64_t root_time = 2 * hour + 4000;
    std::uint64_t at_65 = 0;

    for (std::uint64_t now = 5000; now < 185'000; now += 100, root_time += 100) {
        if (now % 1000 == 0) {
            const bricks::tet::RegisterSummary summary{
                .seq = state.seq, .session = state.session, .root = state.root, .time = root_time, .latest = root_time, .depth = 0};
            resident->receive(summary.encode(), now, 0x100);
        }

        resident->poll(now);
        const auto clock = resident->clock().now(now);
        require(clock + 1 >= last, "it never steps back");
        last = clock;

        if (now == 65'000)
            at_65 = clock;
    }

    require(at_65 + 1000 >= own + 64'000 && at_65 <= own + 64'000 + 1000, "it holds for a minute");
    require(resident->clock().now(185'000) + 6'000 < own + 184'000, "then slews back, 100 ms a second");
}

/// A device whose clock is more than a second behind the root's does not slew toward it: it waits for the root's next
/// command, and takes that one's time (docs/sessions.md#the-clock).
void too_far_behind() {
    using bricks::tet::RegisterPacket;

    esp_partition_t journal{8 * 4096};
    std::mt19937_64 random{4};
    Device resident(&journal, 0x200, MeshNetwork::payload_bytes, false, [&] { return random(); },
                    [](const bricks::tet::Register&) {});
    bricks::tet::Register state{.seq = 1, .session = 1, .root = 0x100, .game = game, .timeline = {}};
    resident.receive(bricks::tet::encode(RegisterPacket{.state = state, .time = 50'000, .latest = 50'000}), 1000, 0x100);
    require(resident.clock()._synchronized && resident.clock().now(1000) == 50'000, "told the time");

    // The root's summaries say its clock is 3 s further on.
    std::uint64_t root_time = 53'000;
    std::uint64_t now = 1000;

    for (; now < 60'000; now += 100, root_time += 100) {
        if (now % 1000 == 0) {
            const bricks::tet::RegisterSummary summary{
                .seq = state.seq, .session = state.session, .root = state.root, .time = root_time, .latest = root_time, .depth = 0};
            resident.receive(summary.encode(), now, 0x100);
        }

        resident.poll(now);
    }

    require(resident.clock().now(now) + 3000 == root_time, "it does not slew forward");

    ++state.seq;
    resident.receive(bricks::tet::encode(RegisterPacket{.state = state, .time = root_time, .latest = root_time}), now, 0x100);
    require(resident.clock()._synchronized && resident.clock().now(now) == root_time, "the next command sets it");
}

} // namespace

// Bounds are against the previous fixed broadcast every 2 s from every resident, measured with this file:
// 2 and 10 packets/s agreeing; line worst 6.6 s (23.7 s at 30 % loss); grid worst 4.7 s (11.1 s);
// rejoin worst 0.7 s; restart clock worst 0.9 s; newcomer worst 0.6 s (1.3 s).
int main() {
    timeline_cap();
    control_and_clock_survive_restart();
    many_admissions_survive_restart();
    later_clocks();
    passed_on();
    too_far_ahead();
    too_far_behind();
    full_journal_stops_input();

    // The Trickle state, clock forwarding and following, and the device journal's bookkeeping (its newest control and
    // clock) are a few fixed fields; nothing grows with neighbours or time.
    std::cout << "sizeof(Device) " << sizeof(Device) << " bytes\n";
    // The relinked class and the admissions found at boot (identity, capacity) take 80 bytes more.
    require(sizeof(Device) <= 1192 + 4 * 128 + 80,
            "session control state stays fixed (1192 bytes before Trickle, the clock and the device journal)");

    // The root speaks at least every 4 s or so, as every clock follows its own.
    require(agreeing_rate(4, 0.0) <= 1.5, "four agreeing residents are quieter than 2 packets/s");
    require(agreeing_rate(20, 0.0) <= 2.0, "twenty agreeing residents are quieter than 10 packets/s");
    require(agreeing_rate(20, 0.3) <= 3.0, "loss costs little extra traffic");

    require(line_latency(0.0).worst <= 1'000, "a command crosses nine hops within a second");
    require(line_latency(0.3).worst <= 3'000, "a command crosses nine lossy hops within 3 s");
    require(grid_latency(0.0).worst <= 1'000, "a command crosses the grid within a second");
    require(grid_latency(0.3).worst <= 3'000, "a command crosses the lossy grid within 3 s");

    require(rejoin_latency(1, 0.0).worst <= 500, "a lonely resident says hello and is repaired at once");
    require(rejoin_latency(2, 0.0).worst <= 2'500, "a returning pair is repaired within one long interval");
    require(rejoin_latency(1, 0.3).worst <= 1'000, "a lonely resident is repaired despite loss");
    require(restart_clock_latency(0.0).worst <= 400, "a restarted resident asks for the clock at once");
    require(restart_clock_latency(0.3).worst <= 600, "a restarted resident gets the clock despite loss");

    // A resident without a register cannot say so, so it waits for a neighbour's next turn.
    require(newcomer_latency(0.0).worst <= 2'500, "a newcomer is served within one long interval");
    require(newcomer_latency(0.3).worst <= 5'000, "a newcomer is served despite loss");
    return 0;
}
