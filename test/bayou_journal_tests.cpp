#include "bricks/tet/bayou_journal.hpp"
#include "bricks/tet/device_journal.hpp"

#include <array>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <source_location>

using bricks::chronicler::Chronicler;
using bricks::tet::BayouJournal;
using bricks::tet::DeviceJournal;
using Bytes = std::vector<std::uint8_t>;

namespace {
void require(bool ok, const char* message, std::source_location where = std::source_location::current()) {
    if (!ok) {
        std::cerr << where.file_name() << ':' << where.line() << ": " << message << '\n';
        std::abort();
    }
}

template <class F> void rejects(F&& action) {
    bool threw = false;
    try {
        action();
    } catch (const std::exception&) {
        threw = true;
    }

    require(threw, "expected rejection");
}

constexpr BayouJournal::Limits limits{.max_record_bytes = 1000, .max_checkpoint_bytes = 1000};
std::vector<std::uint8_t> record(unsigned value) {
    return std::vector<std::uint8_t>(1000, value);
}

void wrap_and_recover() {
    esp_partition_t flash(4 * 4096);
    for (unsigned round = 1; round <= 60; ++round) {
        auto log = Chronicler::load_or_create(&flash, 1, false);
        BayouJournal journal(log, limits);
        unsigned value = 0;
        unsigned recovered = 0;
        auto apply = [&](bool checkpoint, std::span<const std::uint8_t> bytes) {
            if (recovered == 0 && round > 1)
                require(checkpoint, "recover latest checkpoint first");

            value = bytes[0];
            ++recovered;
        };
        journal.recover(apply); // Also exercises an lvalue recovery callback.
        require(value == (round == 1 ? 0 : round - 1), "checkpoint survives repeated wrap and reload");
        // A full reserve is backpressure, not a fault: move the complete image
        // into the reserved space before retrying the unchanged operation.
        try {
            journal.append(record(round));
        } catch (const std::runtime_error&) {
            journal.checkpoint(record(value));
            journal.append(record(round));
        }

        journal.checkpoint(record(round));
        require(journal.checkpoint_serial() >= 2 * round, "u32 frame serial persists across wraps");
    }
}

void exhaustion_preserves_reserve() {
    esp_partition_t flash(4 * 4096);
    auto log = Chronicler::create(&flash, 1, false);
    BayouJournal journal(log, limits);
    rejects([&] { journal.append(record(1)); });
    journal.recover([](bool, auto) {});
    for (unsigned i = 1; i <= 4; ++i)
        journal.append(record(i));

    const auto full = flash.bytes;
    rejects([&] { journal.append(record(5)); });
    require(flash.bytes == full && journal.serial() == 4, "full refusal does not acknowledge or change flash");
    journal.checkpoint(record(4));
    journal.append(record(5));
    rejects([&] { journal.checkpoint(std::vector<std::uint8_t>(1001)); });
    auto reloaded = Chronicler::load(&flash, 1, false);
    BayouJournal recovered(*reloaded, limits);
    unsigned seen = 0;
    recovered.recover([&](bool checkpoint, auto bytes) {
        require(checkpoint == (seen == 0), "checkpoint then suffix");
        require(bytes[0] == 4 + seen, "complete semantic record retained");
        ++seen;
    });
    require(seen == 2, "old disk records omitted during recovery");
}

void checkpoint_write_cuts() {
    esp_partition_t baseline(4 * 4096);
    {
        auto log = Chronicler::create(&baseline, 1, false);
        BayouJournal journal(log, limits);
        journal.recover([](bool, auto) {});
        journal.checkpoint(record(1));
        journal.append(record(2));
        journal.append(record(3));
        journal.append(record(4));
    }

    for (int cut = 0; cut < 30; ++cut) {
        auto flash = baseline;
        auto log = Chronicler::load(&flash, 1, false);
        BayouJournal journal(*log, limits);
        journal.recover([](bool, auto) {});
        flash.writes_until_failure = cut;
        bool failed = false;
        try {
            journal.checkpoint(record(4));
        } catch (const std::exception&) {
            failed = true;
        }

        if (failed)
            rejects([&] { journal.append(record(5)); });

        flash.writes_until_failure = -1;
        auto reloaded = Chronicler::load(&flash, 1, false);
        require(reloaded.has_value(), "interrupted checkpoint log reloads");
        BayouJournal restored(*reloaded, limits);
        unsigned value = 0;
        unsigned count = 0;
        restored.recover([&](bool checkpoint, auto bytes) {
            if (count++ == 0)
                require(checkpoint, "recover old or newly committed checkpoint");

            value = bytes[0];
        });
        require(value == 4 && (count == 1 || count == 4), "cut cannot lose checkpoint suffix");
        restored.checkpoint(record(value));
        restored.append(record(5));
    }
}

void foreign_data_fails_closed() {
    esp_partition_t flash(4 * 4096);
    auto log = Chronicler::create(&flash, 1, false);
    log.push(record(9), false);
    const auto original = flash.bytes;
    BayouJournal journal(log, limits);
    rejects([&] { journal.recover([](bool, auto) {}); });
    rejects([&] { journal.checkpoint(record(1)); });
    require(flash.bytes == original, "foreign data is never erased as Bayou history");
}

void limits_match_physical_capacity() {
    esp_partition_t flash(4 * 4096);
    auto log = Chronicler::create(&flash, 1, false);
    require(log.max_record_size() == 4086, "record capacity excludes sector and CRC framing");
    rejects([&] { BayouJournal journal(log, {.max_record_bytes = 1, .max_checkpoint_bytes = 4080}); });
    rejects([&] { BayouJournal journal(log, {.max_record_bytes = 4080, .max_checkpoint_bytes = 1}); });
    BayouJournal journal(log, {.max_record_bytes = 1, .max_checkpoint_bytes = 4079});
    journal.recover([](bool, auto) {});
    journal.append(std::array<std::uint8_t, 1>{1});
    journal.checkpoint(std::vector<std::uint8_t>(4079, 1));
}
/// Frames in the device journal: control and clock records between them are skipped by recovery; checkpoints still
/// release older frames while the ring wraps, and control survives every wrap.
void device_journal_wraps_with_control() {
    esp_partition_t flash(8 * 4096);
    {
        DeviceJournal device(&flash);
        require(device.start_session(Bytes{0}), "the session starts");
    }

    for (unsigned round = 1; round <= 60; ++round) {
        DeviceJournal device(&flash);
        require(*device.control() == Bytes{static_cast<std::uint8_t>(round - 1)} &&
                    device.clock() == (round == 1 ? std::nullopt : std::optional<std::uint64_t>((round - 1) * 10)),
                "control and clock survive the wraps");

        BayouJournal journal(device, limits);
        unsigned value = 0;
        unsigned recovered = 0;
        journal.recover([&](bool checkpoint, std::span<const std::uint8_t> bytes) {
            if (recovered == 0 && round > 1)
                require(checkpoint, "recover latest checkpoint first");

            value = bytes[0];
            ++recovered;
        });
        require(value == (round == 1 ? 0 : round - 1), "checkpoint survives repeated wrap and reload");

        try {
            journal.append(record(round));
        } catch (const std::runtime_error&) {
            journal.checkpoint(record(value));
            journal.append(record(round));
        }

        require(device.store_clock(round * 10) && device.store_control(Bytes{static_cast<std::uint8_t>(round)}),
                "control between frames");
        journal.checkpoint(record(round));
    }
}

/// Recovery skips the session's records of other kinds. A Bayou journal writes only in the session it was opened in; the next
/// session's history starts empty.
void device_journal_run_ends() {
    esp_partition_t flash(8 * 4096);
    DeviceJournal device(&flash);
    require(device.start_session(Bytes{1}), "the session starts");
    {
        BayouJournal journal(device, limits);
        journal.recover([](bool, auto) {});
        journal.append(record(1));
        Bytes other(20, 0);
        other[0] = 'E';
        require(device.append(other).has_value(), "a record of another kind");
        journal.append(record(2));
    }
    {
        BayouJournal journal(device, limits);
        unsigned recovered = 0;
        journal.recover([&](bool, auto bytes) { require(bytes[0] == ++recovered, "the frames, in order"); });
        require(recovered == 2 && journal.serial() == 2, "around the other record");
        require(device.start_session(Bytes{2}), "the next session starts");
        rejects([&] { journal.append(record(2)); });
    }

    BayouJournal next(device, limits);
    unsigned recovered = 0;
    next.recover([&](bool, auto) { ++recovered; });
    require(recovered == 0 && next.serial() == 0, "the next session's history is empty");
    next.append(record(3));
}

} // namespace

int main() {
    wrap_and_recover();
    exhaustion_preserves_reserve();
    checkpoint_write_cuts();
    foreign_data_fails_closed();
    limits_match_physical_capacity();
    device_journal_wraps_with_control();
    device_journal_run_ends();
    std::cout << "Bayou journal tests passed\n";
}
