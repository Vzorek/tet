// Ticks under a second apart, on the fast-tick test game (docs/rules.md): a pulse's tick every 250 ms and the game's
// every 500 ms on the root fire at the multiples of their periods in game time. Replay after a boot, and the root's view
// of the device from its records, merged into runs or not, agree with the device.

#include "bricks/tet/device_journal.hpp"
#include "bricks/tet/library.hpp"
#include "bricks/tet/partial/device_view.hpp"
#include "bricks/tet/partial/local_play.hpp"
#include "bricks/tet/partial/local_records.hpp"
#include "bricks/tet/partial/outbox.hpp"
#include "bricks/tet/partial/root_play.hpp"
#include "bricks/tet/partial/state_carrier.hpp"
#include "bricks/tet/radio/ack_batch.hpp"

#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <source_location>
#include <string>
#include <vector>

namespace bayou = bricks::tet::bayou;
namespace tet = bricks::tet;
namespace partial = bricks::tet::partial;
using bricks::tet::DeviceJournal;
using Bytes = std::vector<std::uint8_t>;
using Load = std::function<std::unique_ptr<bayou::SessionGame>()>;

namespace {

void require(bool ok, const char* what, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << where.file_name() << ':' << where.line() << ": " << what << '\n';
        std::abort();
    }
}

/// The pulse's state word and the game's.
enum PulseWord : std::size_t { Pulses };
enum RootWord : std::size_t { Beats };

/// A device time whose clocks all read `game`.
bayou::DeviceTime at(std::uint64_t game) {
    return {.now = game, .game = static_cast<std::uint32_t>(game), .session = static_cast<std::uint32_t>(game)};
}

/// One pulse over a device journal that outlives restarts; its ticks merge if `merging`.
struct Pulse {
    std::unique_ptr<bayou::SessionGame> game;
    std::optional<DeviceJournal> journal;
    std::unique_ptr<partial::StateCarrier> carrier;
    partial::Outbox outbox;
    std::unique_ptr<partial::LocalPlay> play;

    Pulse(const Load& load, esp_partition_t& flash, bool fresh, bool merging) {
        game = load();
        journal.emplace(&flash);

        if (fresh)
            require(journal->start_session(Bytes{1}), "a session starts");

        carrier = std::make_unique<partial::StateCarrier>([] { return std::uint64_t{3}; },
                                                          std::span<const partial::LvarTable::Slot>{},
                                                          partial::StateCarrier::Plan{});
        play = std::make_unique<partial::LocalPlay>(*game, *journal, *carrier, outbox);
        play->merging = merging;
        play->open(5, 2, {.mac = {0, 0, 0, 0, 0, 2}, .session_seed = 9});
    }

    /// Asks for ticks every 50 ms of game time from after `from` through `to`.
    void run(std::uint64_t from, std::uint64_t to) {
        for (auto time = from + 50; time <= to; time += 50)
            play->tick(at(time));
    }

    /// The session clock of each `E` record, oldest first.
    std::vector<std::uint32_t> made() const {
        std::vector<std::uint32_t> out;

        journal->records([&](const DeviceJournal::Entry&, std::span<const std::uint8_t> bytes, std::size_t) {
            if (bytes[0] == partial::LocalRecords::event_kind)
                out.push_back(partial::LocalRecords::event(bytes, *game).made);

            return true;
        });

        return out;
    }

    /// Every game record's kind, oldest first.
    std::string kinds() const {
        std::string out;

        journal->records([&](const DeviceJournal::Entry&, std::span<const std::uint8_t> bytes, std::size_t) {
            out.push_back(static_cast<char>(bytes[0]));
            return true;
        });

        return out;
    }

    /// The root's view of the pulse from its records, as a root replays them.
    partial::LocalPlay::State actual() const {
        partial::DeviceView view(*game, 5, 2, {.mac = {0, 0, 0, 0, 0, 2}, .session_seed = 9});

        journal->records([&](const DeviceJournal::Entry&, std::span<const std::uint8_t> bytes, std::size_t) {
            view.admit(bytes);
            return true;
        });

        return view.actual();
    }
};

/// A pulse ticks every 250 ms, each firing at its period's game time, however unevenly it is asked; replay and the
/// root's view agree.
void device(const Load& load, bool merging) {
    esp_partition_t flash(64 * 4096);
    partial::LocalPlay::State state{};

    {
        Pulse pulse(load, flash, true, merging);
        pulse.play->tick(at(0));
        pulse.run(0, 1950);
        require(pulse.play->value(Pulses) == 7, "four pulses a second");
        pulse.play->tick(at(2730)); // Busy since 1.95 s: one firing, at 2.5 s.
        require(pulse.play->value(Pulses) == 8 && pulse.play->next_tick(1) == 2750, "a gap fires once, at the latest period");
        pulse.run(2700, 3000);
        pulse.play->control(); // A pause closes the open run.
        require(pulse.play->value(Pulses) == 10, "and goes on at 2.75 s and 3 s");

        if (merging) {
            require(pulse.kinds() == "CC", "the firings merge into runs, the gap closing the first");
        } else {
            const std::vector<std::uint32_t> times{250, 500, 750, 1000, 1250, 1500, 1750, 2500, 2750, 3000};
            require(pulse.made() == times, "each firing at its period's game time");
        }

        require(pulse.actual() == pulse.play->state(), "the root's view of the records agrees");
        state = pulse.play->state();
    }

    Pulse again(load, flash, false, merging);
    require(again.play->state() == state, "replay restores the pulses");
    again.play->tick(at(3600));
    require(again.play->next_tick(1) == 3750, "after a boot, the next multiple of the period");
}

/// The root ticks every 500 ms; a boot replays its beats and goes on at the next multiple.
void root_ticks(const Load& root) {
    esp_partition_t flash(64 * 4096);
    tet::AckBatch acks;

    const auto open = [&](bool fresh, std::unique_ptr<bayou::SessionGame>& game, std::optional<DeviceJournal>& journal,
                          std::unique_ptr<partial::StateCarrier>& carrier) {
        game = root();
        journal.emplace(&flash);

        if (fresh)
            require(journal->start_session(Bytes{1}), "a session starts");

        carrier = std::make_unique<partial::StateCarrier>([] { return std::uint64_t{5}; },
                                                          std::span<const partial::LvarTable::Slot>{},
                                                          partial::StateCarrier::Plan{});
        auto play = std::make_unique<partial::RootPlay>(*game, *journal, *carrier, acks);
        play->open(5, 1);
        return play;
    };

    {
        std::unique_ptr<bayou::SessionGame> game;
        std::optional<DeviceJournal> journal;
        std::unique_ptr<partial::StateCarrier> carrier;
        auto play = open(true, game, journal, carrier);

        for (std::uint64_t time = 0; time <= 3000; time += 50)
            play->due(at(time));

        require(play->value(Beats) == 6, "a beat every 500 ms");
    }

    std::unique_ptr<bayou::SessionGame> game;
    std::optional<DeviceJournal> journal;
    std::unique_ptr<partial::StateCarrier> carrier;
    auto play = open(false, game, journal, carrier);
    require(play->value(Beats) == 6, "a boot replays the beats");
    play->due(at(3050));
    play->due(at(3450));
    require(play->value(Beats) == 6, "no beat before the next multiple of 500 ms");
    play->due(at(3500));
    require(play->value(Beats) == 7, "the beat at 3.5 s");
}

} // namespace

int main(int argc, char** argv) {
    require(argc == 2, "usage: fast_tick_tests <fast-tick/package.bin>");

    std::ifstream input(argv[1], std::ios::binary);
    const Bytes bytes{std::istreambuf_iterator<char>(input), {}};
    esp_partition_t cache_a(32 * 4096), cache_b(32 * 4096);
    tet::Library library(&cache_a, &cache_b);
    const auto id = library.put(bytes);
    const auto index = tet::decode_package_index(library.package_source(id));
    const auto loader = [&](const char* name) {
        return [&, name] {
            const auto class_index = *index.find_class(name);
            return bayou::load_class<bayou::SessionGame>(index, library.package_code(id), class_index,
                                                         index.adapter_range(class_index, "generic"),
                                                         bayou::SessionGame::arena_bytes);
        };
    };
    const Load pulse = loader("pulse"), root = loader("game");

    device(pulse, false);
    device(pulse, true);
    root_ticks(root);
    std::cout << "ticks under a second apart passed\n";
}
