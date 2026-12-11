#include "bricks/tet/bayou/journal.hpp"
#include "bricks/tet/device_journal.hpp"

#include <array>
#include <cstdlib>
#include <iostream>
#include <source_location>
#include <vector>

namespace {

namespace bayou = bricks::tet::bayou;
using bayou::Result;
using bayou::WriteResult;
using bricks::chronicler::Chronicler;
using bricks::tet::BayouJournal;
using Payload = std::array<std::uint8_t, 1>;
using Replica = bayou::Replica<std::uint32_t, Payload, 1, 2, 1>;
constexpr bayou::Epoch<1> epoch{.epoch = 42, .members = {101}, .authority = 0};
constexpr bayou::Application<std::uint32_t, Payload> application{
    .initial = 0,
    .check = nullptr,
    .apply = [](std::uint32_t& state, const Payload& payload, const auto&) { state += payload.front(); },
};
constexpr std::array targets{bayou::Lattice::Counter};
constexpr bayou::StableContribution increment{
    .authorization = bayou::Authorization::Unconditional, .target = 0, .value = 1};
constexpr bayou::CommitPolicy immediate{.select = bayou::CommitPolicy::timeout_only, .timeout = 0};
constexpr bayou::CommitPolicy delayed{.select = bayou::CommitPolicy::timeout_only, .timeout = 10};

void require(bool condition, const char* message, std::source_location where = std::source_location::current()) {
    if (!condition) {
        std::cerr << where.file_name() << ':' << where.line() << ": " << message << '\n';
        std::abort();
    }
}

bool forget(void*, const auto&) {
    return true;
}

void compact_repeatedly_across_reboots() {
    using Journal = bayou::NativeJournal<1, 1, 160>;
    esp_partition_t flash(4 * 4096);
    for (std::uint32_t round = 1; round <= 200; ++round) {
        auto log = Chronicler::load_or_create(&flash, 1, false);
        Journal journal(log, epoch.epoch);
        Replica replica(epoch, 0, application, targets, immediate, Journal::persist, &journal);
        require(journal.recover(replica), "recover after checkpoint rotation");
        require(replica.retained_operations() == 0 && replica.compacted_count() == round - 1 &&
                    replica.view() == round - 1 && replica.stable_value(0) == round - 1 &&
                    replica.stable_component(0, 0) == round - 1,
                "recover the compacted state, position, and counter");
        bayou::OperationId id;
        auto submit = replica.submit({1}, round, increment, &id);
        if (submit == Result::Full) {
            require(journal.checkpoint(replica) == WriteResult::Accepted, "rotate into the reserved flash sector");
            submit = replica.submit({1}, round, increment, &id);
        }

        require(submit == Result::Applied && id.sequence == round,
                "reuse a slot while preserving the original operation sequence");
        auto commitment = replica.commit(round);
        if (commitment == Result::Full) {
            require(journal.checkpoint(replica) == WriteResult::Accepted, "rotate before writing the pending commit");
            commitment = replica.commit(round);
        }

        require(commitment == Result::Applied, "commit in the absolute sequence");
        const auto before = replica.publication_revision();
        require(journal.compact(replica, round, forget<Replica::OperationType>) == WriteResult::Accepted,
                "persist and then retire the committed operation");
        require(replica.publication_revision() == before && replica.retained_operations() == 0 &&
                    replica.compacted_count() == round && replica.committed_view() == round,
                "retirement preserves published state and drops live history");
    }
}

/// As above, in a device's own journal: a clock save after every round and a control record every tenth sit between
/// the frames; compaction still releases the frames it retires, so the ring wraps many times.
void compact_in_the_device_journal() {
    using Journal = bayou::NativeJournal<1, 1, 160>;
    esp_partition_t flash(8 * 4096);
    {
        bricks::tet::DeviceJournal device(&flash);
        require(device.start_session(std::vector<std::uint8_t>{0}), "the session starts");
    }

    for (std::uint32_t round = 1; round <= 2000; ++round) {
        bricks::tet::DeviceJournal device(&flash);
        Journal journal(device, epoch.epoch);
        Replica replica(epoch, 0, application, targets, immediate, Journal::persist, &journal);
        require(journal.recover(replica), "recover after checkpoint rotation");
        require(replica.compacted_count() == round - 1 && replica.view() == round - 1,
                "recover the compacted state and position");
        require(*device.control() == std::vector<std::uint8_t>{static_cast<std::uint8_t>((round - 1) / 10)},
                "and session control");

        bayou::OperationId id;
        auto submit = replica.submit({1}, round, increment, &id);
        if (submit == Result::Full) {
            require(journal.checkpoint(replica) == WriteResult::Accepted, "rotate into the reserved flash sector");
            submit = replica.submit({1}, round, increment, &id);
        }

        require(submit == Result::Applied && id.sequence == round, "the next sequence");
        auto commitment = replica.commit(round);
        if (commitment == Result::Full) {
            require(journal.checkpoint(replica) == WriteResult::Accepted, "rotate before writing the pending commit");
            commitment = replica.commit(round);
        }

        require(commitment == Result::Applied, "commit in the absolute sequence");
        require(journal.compact(replica, round, forget<Replica::OperationType>) == WriteResult::Accepted,
                "persist and then retire the committed operation");
        require(device.store_clock(round), "a clock save between frames");

        if (round % 10 == 0)
            require(device.store_control(std::vector<std::uint8_t>{static_cast<std::uint8_t>(round / 10)}),
                    "a control record between frames");
    }
}

void compact_preserves_setup_clocks_and_append_suffix() {
    using State = std::array<std::uint32_t, 2>;
    using SetupReplica = bayou::Replica<State, Payload, 1, 3, 1>;
    using Journal = bayou::NativeJournal<1, 1, 192, 12>;
    constexpr bayou::Application<State, Payload> app{
        .initial = {},
        .check = nullptr,
        .apply = [](State& state, const Payload& payload, const auto&) { state[1] += state[0] * payload.front(); },
        .reconcile = nullptr,
        .resolve_stable = nullptr,
        .admit = nullptr,
        .requires_initialization = true,
    };
    // One byte of each 4-byte setup value is enough for these.
    const auto install = [](SetupReplica& replica, std::span<const std::uint8_t, 12> saved) {
        return saved[0] == 3 && saved[4] == 10 && saved[8] == 7 &&
               replica.initialize({saved[0], saved[4]}, std::array<std::uint32_t, 1>{saved[8]});
    };
    esp_partition_t flash(4 * 4096);
    {
        auto log = Chronicler::create(&flash, 1, false);
        Journal journal(log, epoch.epoch);
        SetupReplica replica(epoch, 0, app, targets, delayed, Journal::persist, &journal);
        require(journal.recover(
                    replica,
                    [](auto bytes) {
                        bytes[0] = 3;
                        bytes[4] = 10;
                        bytes[8] = 7;
                        return true;
                    },
                    install),
                "save the original setup");
        require(replica.submit({1}, 100, increment) == Result::Applied &&
                    replica.submit({2}, 105, increment) == Result::Applied && replica.commit(110) == Result::Applied,
                "admit an older committed operation and a newer tentative operation");
        const auto old = flash.bytes;
        require(journal.compact(replica, 0, forget<SetupReplica::OperationType>) == WriteResult::Waiting &&
                    journal.compact(replica, 1) == WriteResult::Waiting && flash.bytes == old,
                "archive and eviction policy both gate retirement");
        require(journal.compact(replica, 1, forget<SetupReplica::OperationType>) == WriteResult::Accepted &&
                    replica.retained_operations() == 1 && replica.view() == State{3, 19},
                "compact the committed prefix with a tentative suffix");
        require(journal.checkpoint(replica) == WriteResult::Accepted, "rewrite a complete compact recovery image");
        require(replica.submit({3}, 112, increment) == Result::Applied, "append after the compact checkpoint");
    }

    auto log = Chronicler::load(&flash, 1, false);
    require(log.has_value(), "reload compact checkpoint");
    Journal journal(*log, epoch.epoch);
    SetupReplica replica(epoch, 0, app, targets, delayed, Journal::persist, &journal);
    require(journal.recover(replica, [](auto) { return false; }, install), "recover with the original setup");
    require(journal.last_record_time() == 112 && replica.compacted_count() == 1 &&
                replica.committed_view() == State{3, 13} && replica.view() == State{3, 28} &&
                replica.stable_value(0) == 10 && replica.stable_component(0, 0) == 3,
            "restored shared baseline and writer totals match the live stream");
    require(replica.commit(114) == Result::Waiting && replica.commit(115) == Result::Applied &&
                replica.committed_view() == State{3, 19},
            "retained operation keeps its original receipt timestamp");
    require(replica.commit(121) == Result::Waiting && replica.commit(122) == Result::Applied,
            "checkpoint tail keeps its original receipt timestamp");
}

/// Admission keeps room for the compact checkpoint and its pending commit reserve, so compaction never runs out.
void admission_keeps_room_for_the_compact_image() {
    {
        using Journal = bayou::NativeJournal<1, 1, 100>;
        esp_partition_t flash(4 * 4096);
        auto log = Chronicler::create(&flash, 1, false);
        Journal journal(log, epoch.epoch);
        Replica replica(epoch, 0, application, targets, immediate, Journal::persist, &journal);
        require(journal.recover(replica), "recover an empty journal");
        const auto original = flash.bytes;
        require(replica.submit({1}, 1, increment) == Result::Full && flash.bytes == original &&
                    replica.retained_operations() == 0,
                "an operation whose compact checkpoint would not fit is refused, though the plain image would");
    }

    using Journal = bayou::NativeJournal<1, 1, 160>;
    esp_partition_t flash(4 * 4096);
    auto log = Chronicler::create(&flash, 1, false);
    Journal journal(log, epoch.epoch);
    Replica replica(epoch, 0, application, targets, immediate, Journal::persist, &journal);
    require(journal.recover(replica) && replica.submit({1}, 1, increment) == Result::Applied &&
                replica.submit({2}, 2, increment) == Result::Applied && replica.commit(2) == Result::Applied,
            "the compact image accommodates one pending commit");
    require(journal.compact_image_bytes() + journal.reserved_bytes() <= 160, "admission counted the compact image");
    require(journal.compact(replica, 1, forget<Replica::OperationType>) == WriteResult::Accepted &&
                replica.retained_operations() == 1 && journal.reserved_bytes() > 0,
            "the compact image keeps its pending commit reserve");
    require(replica.commit(2) == Result::Applied &&
                journal.compact(replica, 2, forget<Replica::OperationType>) == WriteResult::Accepted &&
                journal.reserved_bytes() == 0,
            "the pending commit spends its reserve");
}

void power_cut_keeps_old_or_new_complete_image() {
    using Journal = bayou::NativeJournal<1, 1, 160>;
    esp_partition_t baseline(4 * 4096);
    {
        auto log = Chronicler::create(&baseline, 1, false);
        Journal journal(log, epoch.epoch);
        Replica replica(epoch, 0, application, targets, delayed, Journal::persist, &journal);
        require(journal.recover(replica) && replica.submit({1}, 100, increment) == Result::Applied &&
                    replica.submit({2}, 105, increment) == Result::Applied && replica.commit(110) == Result::Applied,
                "prepare a durable checkpoint candidate");
    }

    bool recovered_old = false;
    bool recovered_new = false;
    for (int cut = 0; cut < 15; ++cut) {
        auto flash = baseline;
        {
            auto log = Chronicler::load(&flash, 1, false);
            require(log.has_value(), "open the baseline flash state");
            Journal journal(*log, epoch.epoch);
            Replica replica(epoch, 0, application, targets, delayed, Journal::persist, &journal);
            require(journal.recover(replica), "replay the baseline");
            flash.writes_until_failure = cut;
            const auto outcome = journal.compact(replica, 1, forget<Replica::OperationType>);
            require(outcome == WriteResult::Accepted || outcome == WriteResult::Fault, "inject a write failure");
            if (outcome == WriteResult::Fault) {
                require(replica.retained_operations() == 2 && replica.compacted_count() == 0,
                        "failed checkpoint does not retire any live history");
                require(replica.commit(115) == Result::JournalFault, "faulted journal cannot write");
            }
        }

        flash.writes_until_failure = -1;
        auto log = Chronicler::load(&flash, 1, false);
        require(log.has_value(), "reopen flash after the cut");
        Journal journal(*log, epoch.epoch);
        Replica replica(epoch, 0, application, targets, delayed, Journal::persist, &journal);
        require(journal.recover(replica) && journal.last_record_time() == 110 && replica.view() == 3 &&
                    replica.committed_view() == 1 && replica.stable_component(0, 0) == 2,
                "either durable image restores the same visible state and high-water clock");
        recovered_old |= replica.compacted_count() == 0 && replica.retained_operations() == 2;
        recovered_new |= replica.compacted_count() == 1 && replica.retained_operations() == 1;
    }

    require(recovered_old && recovered_new, "exercise both outcomes of atomic replacement");
}

void seal_only_checkpoint() {
    using Journal = bayou::NativeJournal<1, 1, 160>;
    esp_partition_t flash(4 * 4096);
    {
        auto log = Chronicler::create(&flash, 1, false);
        Journal journal(log, epoch.epoch);
        Replica replica(epoch, 0, application, targets, immediate, Journal::persist, &journal);
        require(journal.recover(replica) && replica.seal(5, 7) == Result::Applied &&
                    journal.compact(replica, 0) == WriteResult::Accepted,
                "compact a seal when no operations have committed");
    }

    auto log = Chronicler::load(&flash, 1, false);
    require(log.has_value(), "reload the seal checkpoint");
    Journal journal(*log, epoch.epoch);
    Replica replica(epoch, 0, application, targets, immediate, Journal::persist, &journal);
    require(journal.recover(replica) &&
                replica.latest_seal(0) == bayou::Watermark{.origin = 0, .sequence = 0, .timestamp = 5} &&
                replica.compacted_count() == 0 && replica.has_compaction() && journal.last_record_time() == 7,
            "recover the seal and receipt clock from a zero-position compact checkpoint");
    bayou::OperationId id;
    require(replica.submit({1}, 8, increment, &id) == Result::Applied && replica.operation(id)->timestamp == 6,
            "a new operation uses the recovered seal when initializing its timestamp");
}

struct LegacyState {
    std::uint32_t count;
};

template <class Journal, class R>
concept CanCompact = requires(Journal& journal, R& replica) { journal.compact(replica, 0); };

void legacy_state_remains_usable() {
    using Journal = bayou::NativeJournal<1, 1, 160>;
    using LegacyReplica = bayou::Replica<LegacyState, Payload, 1, 2>;
    static_assert(!CanCompact<Journal, LegacyReplica>);
    constexpr bayou::Application<LegacyState, Payload> app{
        .initial = {},
        .check = nullptr,
        .apply = [](LegacyState& state, const Payload& payload, const auto&) { state.count += payload.front(); },
    };
    esp_partition_t flash(4 * 4096);
    {
        auto log = Chronicler::create(&flash, 1, false);
        Journal journal(log, epoch.epoch);
        LegacyReplica replica(epoch, 0, app, {}, immediate, Journal::persist, &journal);
        require(journal.recover(replica) && replica.submit({1}, 1) == Result::Applied &&
                    journal.checkpoint(replica) == WriteResult::Accepted,
                "write a legacy checkpoint for an application with a custom state type");
    }

    auto log = Chronicler::load(&flash, 1, false);
    require(log.has_value(), "reload the legacy checkpoint");
    Journal journal(*log, epoch.epoch);
    LegacyReplica replica(epoch, 0, app, {}, immediate, Journal::persist, &journal);
    require(journal.recover(replica) && replica.view().count == 1, "replay the legacy checkpoint");
}

void malformed_compact_images_fail_recovery() {
    using Journal = bayou::NativeJournal<1, 1, 160>;
    esp_partition_t original(4 * 4096);
    {
        auto log = Chronicler::create(&original, 1, false);
        Journal journal(log, epoch.epoch);
        Replica replica(epoch, 0, application, targets, immediate, Journal::persist, &journal);
        require(journal.recover(replica) && replica.submit({1}, 1, increment) == Result::Applied &&
                    replica.commit(1) == Result::Applied &&
                    journal.compact(replica, 1, forget<Replica::OperationType>) == WriteResult::Accepted,
                "write a valid compact image");
    }

    std::vector<std::uint8_t> image;
    {
        auto log = Chronicler::load(&original, 1, false);
        require(log.has_value(), "read the compact frame");
        BayouJournal raw(*log, {.max_record_bytes = 160, .max_checkpoint_bytes = 160});
        raw.recover([&](bool checkpoint, auto bytes) {
            require(checkpoint && bytes.front() == 3, "use the versioned compact body");
            image.assign(bytes.begin(), bytes.end());
        });
    }

    for (std::size_t corrupt = 0; corrupt < 3; ++corrupt) {
        auto bytes = image;
        if (corrupt == 0)
            bytes.pop_back();

        if (corrupt == 1)
            bytes.push_back(0);

        if (corrupt == 2)
            bytes[28] = 0xff; // Greatest operation's origin.

        esp_partition_t flash(4 * 4096);
        auto log = Chronicler::create(&flash, 1, false);
        BayouJournal raw(log, {.max_record_bytes = 160, .max_checkpoint_bytes = 160});
        raw.recover([](bool, auto) {});
        raw.checkpoint(bytes);
        Journal journal(log, epoch.epoch);
        Replica replica(epoch, 0, application, targets, immediate, Journal::persist, &journal);
        require(!journal.recover(replica), "reject malformed bodies even when the frame CRC is valid");
        require(replica.submit({2}, 2) == Result::JournalFault, "failed recovery leaves the writer disabled");
    }
}

} // namespace

int main() {
    compact_repeatedly_across_reboots();
    compact_in_the_device_journal();
    compact_preserves_setup_clocks_and_append_suffix();
    admission_keeps_room_for_the_compact_image();
    power_cut_keeps_old_or_new_complete_image();
    malformed_compact_images_fail_recovery();
    seal_only_checkpoint();
    legacy_state_remains_usable();
}
