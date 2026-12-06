#include "bricks/tet/bayou/journal.hpp"
#include "bricks/tet/bayou/root_archive.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <limits>
#include <source_location>
#include <vector>

namespace {

namespace bayou = bricks::tet::bayou;
using bayou::Result;
using bayou::WriteResult;
using bricks::chronicler::Chronicler;
using Payload = std::array<std::uint8_t, 1>;
using Replica = bayou::Replica<std::uint32_t, Payload, 1, 3>;
using DeviceJournal = bayou::NativeJournal<1, 1, 160>;
using RootJournal = bayou::NativeJournal<1, 1, 160, 0, bayou::RootArchive>;
constexpr bayou::Epoch<1> epoch{.epoch = 42, .members = {101}, .authority = 0};
constexpr bayou::Application<std::uint32_t, Payload> application{
    .initial = 0,
    .check = nullptr,
    .apply = [](std::uint32_t& state, const Payload& payload, const auto&) { state += payload.front(); },
};
constexpr bayou::CommitPolicy immediate{.select = bayou::CommitPolicy::timeout_only, .timeout = 0};

void require(bool condition, const char* message, std::source_location where = std::source_location::current()) {
    if (condition)
        return;

    std::cerr << where.file_name() << ':' << where.line() << ": " << message << '\n';
    std::abort();
}

bool forget(void*, const Replica::OperationType&) {
    return true;
}

void flash_wrap_power_cuts() {
    esp_partition_t flash(4 * 4096);
    {
        auto log = Chronicler::create(&flash, 1, false);
        DeviceJournal journal(log, epoch.epoch);
        Replica replica(epoch, 0, application, {}, immediate, DeviceJournal::persist, &journal);
        require(journal.recover(replica), "open empty device journal");
        for (std::uint32_t now = 1; now < 300; ++now) {
            auto submitted = replica.submit({1}, now);
            if (submitted == Result::Full) {
                require(journal.checkpoint(replica) == WriteResult::Accepted, "rotate before admission");
                submitted = replica.submit({1}, now);
            }

            require(submitted == Result::Applied, "submit the next device operation");
            auto committed = replica.commit(now);
            if (committed == Result::Full) {
                require(journal.checkpoint(replica) == WriteResult::Accepted, "rotate before commitment");
                committed = replica.commit(now);
            }

            require(committed == Result::Applied, "commit the next device operation");
            // Catch a checkpoint whose next write crosses the metadata generation boundary.
            const auto prior = flash;
            const auto result = journal.compact(replica, now, forget);
            require(result == WriteResult::Accepted, "compact the next device operation");
            const auto metadata_end = flash.bytes.begin() + 2 * 4096;
            if (std::equal(flash.bytes.begin(), metadata_end, prior.bytes.begin()))
                continue;

            // Both metadata sectors have been initialized after the first wrap.
            if (flash.bytes[4096] == 0xff)
                continue;

            unsigned write_faults = 0;
            unsigned erase_faults = 0;
            for (const bool erase : {false, true}) {
                for (int cut = 0; cut != 24; ++cut) {
                    auto interrupted = prior;
                    WriteResult compacted;
                    {
                        auto active = Chronicler::load(&interrupted, 1, false);
                        require(active.has_value(), "load just before the wrapping checkpoint");
                        DeviceJournal writer(*active, epoch.epoch);
                        Replica recovering(epoch, 0, application, {}, immediate, DeviceJournal::persist, &writer);
                        require(writer.recover(recovering) && recovering.compacted_count() == now - 1,
                                "restore the committed operation before the cut");
                        (erase ? interrupted.erases_until_failure : interrupted.writes_until_failure) = cut;
                        compacted = writer.compact(recovering, now, forget);
                        require(compacted == WriteResult::Accepted || compacted == WriteResult::Fault,
                                "checkpoint completes or faults at the injected boundary");
                        if (compacted == WriteResult::Fault) {
                            (erase ? erase_faults : write_faults)++;
                            require(recovering.compacted_count() == now - 1 && recovering.retained_operations() == 1,
                                    "failed write leaves the live compaction boundary unchanged");
                        }
                    }

                    interrupted.erases_until_failure = interrupted.writes_until_failure = -1;
                    auto active = Chronicler::load(&interrupted, 1, false);
                    require(active.has_value(), "load the wrapping device journal after the cut");
                    DeviceJournal writer(*active, epoch.epoch);
                    Replica recovered(epoch, 0, application, {}, immediate, DeviceJournal::persist, &writer);
                    require(writer.recover(recovered) && recovered.committed_view() == now &&
                                recovered.progress().committed == now && writer.last_record_time() == now,
                            "checkpoint replacement preserves every acknowledged operation and commit");
                    if (recovered.compacted_count() == now - 1)
                        require(writer.compact(recovered, now, forget) == WriteResult::Accepted,
                                "retry the interrupted checkpoint after recovery");

                    bayou::OperationId following;
                    require(recovered.submit({1}, now + 1, {}, &following) == Result::Applied &&
                                following.sequence == now + 1,
                            "continue admission with the next absolute sequence");
                }
            }

            require(write_faults > 3 && erase_faults > 0, "exercise failures during sector replacement");
            return;
        }
    }

    require(false, "reach a wrapping checkpoint");
}

void maximum_receipt_clock_survives_compaction() {
    constexpr auto maximum = std::numeric_limits<std::uint32_t>::max();
    esp_partition_t flash(4 * 4096);
    {
        auto log = Chronicler::create(&flash, 1, false);
        DeviceJournal journal(log, epoch.epoch);
        Replica replica(epoch, 0, application, {}, immediate, DeviceJournal::persist, &journal);
        require(journal.recover(replica) && replica.submit({1}, maximum) == Result::Applied &&
                    replica.commit(maximum) == Result::Applied && replica.seal(maximum, maximum) == Result::Applied &&
                    journal.compact(replica, 1, forget) == WriteResult::Accepted,
                "checkpoint the maximum receipt clock and Lamport watermark");
    }

    auto log = Chronicler::load(&flash, 1, false);
    require(log.has_value(), "load the maximum-clock journal");
    DeviceJournal journal(*log, epoch.epoch);
    Replica replica(epoch, 0, application, {}, immediate, DeviceJournal::persist, &journal);
    require(journal.recover(replica) && journal.last_record_time() == maximum &&
                replica.latest_seal(0) == bayou::Watermark{.origin = 0, .sequence = 1, .timestamp = maximum},
            "recover both clocks without wrapping");
    require(replica.submit({1}, maximum - 1) == Result::Invalid && replica.submit({1}, maximum) == Result::Full,
            "reject clock regression and refuse to advance a saturated Lamport clock");
}

class TempDirectory {
  public:
    TempDirectory() {
        auto pattern = (std::filesystem::temp_directory_path() / "bayou-storage-XXXXXX").string();
        require(::mkdtemp(pattern.data()) != nullptr, "create archive test directory");
        path = pattern;
    }

    ~TempDirectory() {
        std::filesystem::remove_all(path);
    }

    std::filesystem::path path;
};

void root_capacity_requires_fresh_file_owner() {
    const TempDirectory dir;
    const auto path = dir.path / "root";
    std::uintmax_t size;
    {
        bayou::RootArchiveFile file(path);
        RootJournal journal(file, epoch.epoch);
        Replica replica(epoch, 0, application, {}, immediate, RootJournal::persist, &journal);
        require(journal.recover(replica) && replica.submit({3}, 1) == Result::Applied,
                "persist an operation at the archive cap boundary");
        size = std::filesystem::file_size(path);
    }

    {
        bayou::RootArchiveFile file(path, size);
        RootJournal journal(file, epoch.epoch);
        Replica replica(epoch, 0, application, {}, immediate, RootJournal::persist, &journal);
        require(journal.recover(replica) && replica.view() == 3 && replica.committed_view() == 0,
                "restore the pending operation with the smaller cap");
        require(replica.commit(2) == Result::Full && replica.progress().committed == 0 &&
                    std::filesystem::file_size(path) == size,
                "a full archive retains the exact history and pending commitment");
    }

    {
        bayou::RootArchiveFile file(path);
        RootJournal journal(file, epoch.epoch);
        Replica replica(epoch, 0, application, {}, immediate, RootJournal::persist, &journal);
        require(journal.recover(replica) && replica.commit(2) == Result::Applied && replica.committed_view() == 3,
                "reopen with room to persist the pending commitment");
    }
}

void root_checkpoint_requires_original_admission() {
    const TempDirectory dir;
    const auto path = dir.path / "original";
    {
        bayou::RootArchiveFile file(path);
        RootJournal journal(file, epoch.epoch);
        Replica replica(epoch, 0, application, {}, immediate, RootJournal::persist, &journal);
        require(journal.recover(replica) && replica.submit({3}, 1) == Result::Applied &&
                    replica.commit(1) == Result::Applied &&
                    journal.compact(replica, 1, forget) == WriteResult::Accepted,
                "write an archive with the original admission and its compact checkpoint");
    }

    std::vector<std::uint8_t> admission;
    std::vector<std::uint8_t> checkpoint;
    {
        bayou::RootArchiveFile file(path);
        bayou::RootArchive archive(file, {.max_record_bytes = 160, .max_checkpoint_bytes = 160});
        archive.recover([&](bool is_checkpoint, auto bytes) {
            require(is_checkpoint, "select the compact checkpoint");
            checkpoint.assign(bytes.begin(), bytes.end());
            archive.initial_frame([&](bool initial_checkpoint, auto initial) {
                require(!initial_checkpoint, "read the original admission");
                admission.assign(initial.begin(), initial.end());
            });
        });
    }

    for (unsigned variant = 0; variant < 4; ++variant) {
        const auto copy = dir.path / std::to_string(variant);
        {
            bayou::RootArchiveFile file(copy);
            bayou::RootArchive archive(file, {.max_record_bytes = 160, .max_checkpoint_bytes = 160});
            archive.recover([](bool, auto) {});
            auto first = admission;
            if (variant == 1)
                first.at(8) ^= 1; // First member's identity.

            if (variant == 2)
                first.pop_back(); // Initial packet length no longer matches.

            if (variant != 3)
                archive.append(first);

            archive.checkpoint(checkpoint);
        }

        const auto before = std::filesystem::file_size(copy);
        bayou::RootArchiveFile file(copy);
        RootJournal journal(file, epoch.epoch);
        Replica replica(epoch, 0, application, {}, immediate, RootJournal::persist, &journal);
        require(journal.recover(replica) == (variant == 0),
                "require the original admission before accepting a complete compact checkpoint");
        if (variant != 0) {
            require(replica.pristine() && replica.submit({1}, 2) == Result::JournalFault,
                    "reject the compact state before replay and disable live writes");
            require(std::filesystem::file_size(copy) == before, "preserve the failed archive");
        }
    }
}

void root_recovery_checks_proof_horizon_and_snapshot_totals() {
    using ProofReplica = bayou::Replica<std::uint32_t, Payload, 1, 3, 1>;
    using Store = bayou::ArchivedStore<ProofReplica, RootJournal>;
    constexpr std::array targets{bayou::Lattice::Counter};
    constexpr bayou::StableContribution increment{
        .authorization = bayou::Authorization::Unconditional, .target = 0, .value = 1};
    constexpr bayou::StableContribution dependent{
        .authorization = bayou::Authorization::Stable,
        .target = 0,
        .value = 1,
        .threshold = bayou::no_target,
        .threshold_value = 0,
        .requires_id = {.origin = 0, .sequence = 2},
    };
    const TempDirectory dir;
    const auto path = dir.path / "original";
    {
        bayou::RootArchiveFile file(path);
        RootJournal journal(file, epoch.epoch);
        ProofReplica replica(epoch, 0, application, targets, immediate, RootJournal::persist, &journal);
        Store store(replica, journal);
        replica.bind_archive_lookup(Store::lookup, &store);
        require(journal.recover(replica), "open the root proof archive");
        for (std::uint32_t now = 1; now <= 2; ++now)
            require(replica.submit({now}, now, increment) == Result::Applied && replica.commit(now) == Result::Applied,
                    "archive the old proof admissions");

        require(journal.compact(replica, 2, Store::can_forget, &store) == WriteResult::Accepted &&
                    replica.submit({3}, 3, dependent) == Result::Applied,
                "write a suffix admission that needs an exact archived proof");
    }

    struct Frame {
        bool checkpoint;
        std::vector<std::uint8_t> bytes;
    };
    std::vector<Frame> frames;
    {
        bayou::RootArchiveFile file(path);
        bayou::RootArchive archive(file, {.max_record_bytes = 160, .max_checkpoint_bytes = 160});
        archive.recover([](bool, auto) {});
        archive.visit_history([&](bool checkpoint, auto bytes) {
            frames.push_back({checkpoint, {bytes.begin(), bytes.end()}});
            return true;
        });
    }

    require(frames.size() == 6 && frames[4].checkpoint && !frames[2].checkpoint && !frames[5].checkpoint,
            "locate the original proof and the dependent suffix");
    const auto future_proof = dir.path / "future-proof";
    {
        bayou::RootArchiveFile file(future_proof);
        bayou::RootArchive archive(file, {.max_record_bytes = 160, .max_checkpoint_bytes = 160});
        archive.recover([](bool, auto) {});
        for (const auto index : {0, 1, 3, 4, 5, 2}) {
            const auto& frame = frames[index];
            if (frame.checkpoint)
                archive.checkpoint(frame.bytes);
            else
                archive.append(frame.bytes);
        }
    }

    const auto wrong_total = dir.path / "wrong-total";
    {
        bayou::RootArchiveFile file(wrong_total);
        bayou::RootArchive archive(file, {.max_record_bytes = 160, .max_checkpoint_bytes = 160});
        archive.recover([](bool, auto) {});
        constexpr std::size_t stable_total = 12 + (7 + 5 + 1) * sizeof(std::uint32_t);
        require(frames[4].bytes.at(stable_total) == 2, "locate the compact counter summary");
        frames[4].bytes[stable_total] = 3;
        for (const auto& frame : frames) {
            if (frame.checkpoint)
                archive.checkpoint(frame.bytes);
            else
                archive.append(frame.bytes);
        }
    }

    for (const auto& candidate : {path, future_proof, wrong_total}) {
        bayou::RootArchiveFile file(candidate);
        RootJournal journal(file, epoch.epoch);
        ProofReplica replica(epoch, 0, application, targets, immediate, RootJournal::persist, &journal);
        Store store(replica, journal);
        replica.bind_archive_lookup(Store::lookup, &store);
        require(journal.recover(replica) == (candidate == path),
                "require earlier proof and consistent writer contributions during compact replay");
    }
}

} // namespace

int main() {
    flash_wrap_power_cuts();
    maximum_receipt_clock_survives_compaction();
    root_capacity_requires_fresh_file_owner();
    root_checkpoint_requires_original_admission();
    root_recovery_checks_proof_horizon_and_snapshot_totals();
}
