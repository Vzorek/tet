// A device's one journal: control records where the newest wins, runs as Chronicler sessions, game records under
// one overwrite rule (docs/storage.md).

#include "bricks/tet/device_journal.hpp"

#include <cstdlib>
#include <iostream>
#include <source_location>
#include <vector>

using bricks::tet::DeviceJournal;
using Bytes = std::vector<std::uint8_t>;

namespace {

void require(bool ok, const char* what, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << where.file_name() << ':' << where.line() << ": " << what << '\n';
        std::abort();
    }
}

std::size_t count(const DeviceJournal& journal) {
    std::size_t out = 0;
    journal.records([&](const auto&, auto, std::size_t) {
        ++out;
        return true;
    });

    return out;
}

Bytes game(std::uint8_t kind, std::size_t size, std::uint8_t fill) {
    Bytes out(size, fill);
    out[0] = kind;
    return out;
}

/// Releases every game record: compaction as a game with a full root might do it.
struct All final : DeviceJournal::Records {
    bool discardable(const DeviceJournal::Entry&, std::span<const std::uint8_t>) const override {
        return true;
    }
};

void fresh_and_control() {
    esp_partition_t flash(8 * 4096);
    {
        DeviceJournal journal(&flash);
        require(!journal.control() && !journal.started() && !journal.clock(), "a fresh journal holds nothing");
        require(journal.start_session(Bytes{1, 2, 3}), "the first session starts");
        require(journal.store_clock(1000) && journal.store_control(Bytes{4}), "control and clock");
    }

    DeviceJournal journal(&flash);
    require(journal.started() && *journal.control() == Bytes{4} && journal.clock() == 1000u,
            "the newest control and clock survive a reopen");
}

void control_never_fills() {
    // 8 sectors: 2 metadata, 6 data. A day of 10 s clock saves is 8,640 records.
    esp_partition_t flash(8 * 4096);
    {
        DeviceJournal journal(&flash);
        require(journal.start_session(Bytes{9}), "start");

        for (std::uint64_t time = 1; time <= 8640; ++time) {
            require(journal.store_clock(time * 10'000), "alone, the clock save always finds room");

            if (time % 1000 == 0)
                require(journal.store_control(Bytes{static_cast<std::uint8_t>(time / 1000)}), "control too");
        }
    }

    DeviceJournal again(&flash);
    require(again.started() && again.clock() == 86'400'000u && *again.control() == Bytes{8},
            "the newest control and clock were carried forward, never lost");

    // A game with a partial root keeps its records for the session: one pins its sector, so clock saves behind it do fill
    // the ring.
    esp_partition_t pinned(8 * 4096);
    DeviceJournal journal(&pinned);
    require(journal.start_session(Bytes{9}) && journal.append(game('E', 40, 1)).has_value(), "a kept game record");
    std::uint64_t saves = 0;

    while (journal.store_clock(++saves * 10'000) && saves < 100'000) {
    }

    require(saves > 1000 && saves < 100'000, "then the ring fills");
    require(count(journal) == 1 && journal.clock() == (saves - 1) * 10'000, "keeping the record and the last clock");
}

void full_stops_and_new_run_starts() {
    esp_partition_t flash(8 * 4096);
    DeviceJournal journal(&flash);
    require(journal.start_session(Bytes{1}), "start");
    std::size_t written = 0;

    while (journal.append(game('E', 200, static_cast<std::uint8_t>(written))))
        ++written;

    require(written > 50, "the ring fills with game records");
    const auto before = flash.bytes;
    require(!journal.append(game('E', 200, 0)) && flash.bytes == before, "full: refused, flash unchanged");

    // A full session can still be ended: the new session's S overwrites the old session, all but its newest control.
    require(journal.start_session(Bytes{2}), "a new session starts on a full journal");
    require(count(journal) == 0 && journal.append(game('E', 200, 0)).has_value(), "with room for its records");

    DeviceJournal again(&flash);
    require(*again.control() == Bytes{2} && count(again) == 1, "after a reopen: the new session only");
}

void power_cut_before_new_start() {
    esp_partition_t flash(8 * 4096);
    {
        DeviceJournal journal(&flash);
        require(journal.start_session(Bytes{1}), "start");
        require(journal.append(game('E', 30, 7)).has_value(), "a record of the first session");
    }

    // Each write position of the next session's start, power lost there.
    int kept = 0, started = 0;

    for (int cut = 0; cut < 12; ++cut) {
        esp_partition_t copy = flash;
        bool done = false;
        {
            DeviceJournal journal(&copy);
            copy.writes_until_failure = cut;

            try {
                done = journal.start_session(Bytes{2});
            } catch (const std::exception&) {
            }

            copy.writes_until_failure = -1;
        }

        DeviceJournal again(&copy);
        const auto control = *again.control();

        if (control == Bytes{1}) {
            require(count(again) == 1, "the old session stays in force with its records");
            ++kept;
        } else {
            require(control == Bytes{2} && count(again) == 0, "or the new session has started, empty");
            ++started;
        }

        if (cut == 11)
            require(done, "enough writes complete the start");
    }

    require(kept > 0 && started > 0, "both outcomes occur across the cuts");
}

void game_policy_compacts() {
    esp_partition_t flash(8 * 4096);
    DeviceJournal journal(&flash);
    All all;
    require(journal.start_session(Bytes{1}), "start");
    journal.use(&all);

    for (int i = 0; i < 2000; ++i)
        require(journal.append(game('B', 100, 1)).has_value(),
                "released records of a game with a full root are overwritten");

    require(*journal.control() == Bytes{1}, "the session's control survives");
    DeviceJournal again(&flash);
    require(again.started() && *again.control() == Bytes{1}, "also after a reopen");
}

/// Increments: each `I` is a change after the newest `S` or `K`; boot hands them back in order, and the copy-forward
/// writes the whole state as one `K` once per lap, so they never fill the ring. Here the state is a list of bytes and a
/// change appends one.
void increments() {
    esp_partition_t flash(8 * 4096);
    Bytes state{1};
    {
        DeviceJournal journal(&flash);
        journal.compact_with([&] { return state; });
        require(journal.start_session(state), "start");

        for (int i = 0; i < 100; ++i) {
            state.push_back(static_cast<std::uint8_t>(i));
            require(journal.store_increment(Bytes{static_cast<std::uint8_t>(i)}), "an increment");
        }
    }

    const auto rebuild = [](DeviceJournal& journal) {
        auto out = *journal.control();

        for (const auto& change : journal.take_increments())
            out.insert(out.end(), change.begin(), change.end());

        return out;
    };
    {
        DeviceJournal journal(&flash);
        require(rebuild(journal) == state && *journal.control() == Bytes{1}, "boot rebuilds the state from S and I");
        require(journal.take_increments().empty(), "taken once");
    }

    // Many laps of the ring: compaction keeps them from filling it. The state stays below one record.
    {
        DeviceJournal journal(&flash);
        auto base = rebuild(journal);
        state = base;
        journal.compact_with([&] { return state; });

        for (int i = 0; i < 20'000; ++i) {
            if (state.size() > 1000)
                state.resize(1);

            state.push_back(static_cast<std::uint8_t>(i));

            if (state.size() == 2)
                require(journal.store_control(state), "a whole state now and then");
            else
                require(journal.store_increment(Bytes{static_cast<std::uint8_t>(i)}), "never full");
        }
    }

    DeviceJournal again(&flash);
    require(rebuild(again) == state, "after many laps, the same state");

    // A power cut while the next session starts keeps the previous session's increments with its newest control.
    int kept = 0, started = 0;

    for (int cut = 0; cut < 12; ++cut) {
        esp_partition_t copy = flash;
        {
            DeviceJournal journal(&copy);
            journal.take_increments();
            journal.compact_with([&] { return state; });
            copy.writes_until_failure = cut;

            try {
                journal.start_session(Bytes{2});
            } catch (const std::exception&) {
            }

            copy.writes_until_failure = -1;
        }

        DeviceJournal after(&copy);
        const auto found = rebuild(after);

        if (found == state)
            ++kept;
        else
            require(found == Bytes{2} && ++started, "the old state with its increments, or the new session");
    }

    require(kept > 0 && started > 0, "both outcomes occur across the cuts");

    // Without a compaction an increment cannot be carried forward.
    esp_partition_t bare(8 * 4096);
    DeviceJournal journal(&bare);
    require(journal.start_session(Bytes{1}), "start");
    bool thrown = false;

    try {
        journal.store_increment(Bytes{1});
    } catch (const std::logic_error&) {
        thrown = true;
    }

    require(thrown, "an increment needs compact_with");
}

void synced_requests() {
    esp_partition_t flash(8 * 4096);
    DeviceJournal journal(&flash);
    require(journal.start_session(Bytes{1}), "start");
    require(journal.append(game('E', 20, 0)).has_value(), "an event");
    const auto first = journal.append(game('R', 20, 1), true);
    const auto second = journal.append(game('R', 20, 2), true);
    require(first && second, "two requests, pushed to be synced");
    require(journal.log().mark_synced(*first), "the first acked");

    // Acks are cumulative and in order: every request from the first unsynced record on is still waiting.
    DeviceJournal again(&flash);
    const auto first_unsynced = again.log().get_unsynced();
    std::vector<std::uint8_t> waiting;
    again.records([&](const DeviceJournal::Entry&, std::span<const std::uint8_t> bytes, std::size_t index) {
        if (bytes[0] == 'R' && first_unsynced && index >= *first_unsynced)
            waiting.push_back(bytes[1]);

        return true;
    });

    require(waiting == std::vector<std::uint8_t>{2}, "after a reopen only the second request waits");
    require(again.log().is_synced(*first_unsynced - 1), "and the first reads as synced by its index");
}

} // namespace

int main() {
    fresh_and_control();
    control_never_fills();
    full_stops_and_new_run_starts();
    power_cut_before_new_start();
    game_policy_compacts();
    synced_requests();
    increments();
    std::cout << "device journal passed\n";
}
