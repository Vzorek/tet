#include "bricks/tet/bayou/journal.hpp"
#include "bricks/tet/bayou/root_archive.hpp"
#include "bricks/tet/bayou/owner_link.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <limits>
#include <numeric>
#include <source_location>
#include <string_view>
#include <vector>

namespace {
namespace bayou = bricks::tet::bayou;
using bayou::Result;
using bayou::WriteResult;
using Clock = std::chrono::steady_clock;
constexpr bayou::CommitPolicy immediate{.select = bayou::CommitPolicy::timeout_only, .timeout = 0};

void require(bool condition, const char* message, std::source_location where = std::source_location::current()) {
    if (condition)
        return;

    std::cerr << where.file_name() << ':' << where.line() << ": " << message << '\n';
    std::exit(1);
}

struct Samples {
    std::vector<std::uint64_t> ns;

    template <class Run> auto measure(Run&& run) {
        const auto start = Clock::now();
        auto result = run();
        const auto end = Clock::now();
        ns.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count());
        return result;
    }

    void print() {
        require(!ns.empty(), "sample set must not be empty");
        std::ranges::sort(ns);
        const auto percentile = [&](std::size_t p) { return ns[(p * ns.size() + 99) / 100 - 1]; };
        const auto mean = std::accumulate(ns.begin(), ns.end(), 0.0) / ns.size();
        std::cout << "{\"samples\":" << ns.size() << ",\"mean_ns\":" << mean << ",\"p50_ns\":" << percentile(50)
                  << ",\"p95_ns\":" << percentile(95) << ",\"p99_ns\":" << percentile(99) << ",\"max_ns\":" << ns.back()
                  << '}';
    }
};

using StoragePayload = std::array<std::uint8_t, 1>;
using StorageState = std::array<std::uint32_t, 1>;
using StorageReplica = bayou::Replica<StorageState, StoragePayload, 1, 4, 1>;
using FlashJournal = bayou::NativeJournal<1, 1, 256>;
using ArchiveJournal = bayou::NativeJournal<1, 1, 256, 0, bayou::RootArchive>;
using Chronicler = bricks::chronicler::Chronicler;
constexpr bayou::Epoch<1> storage_epoch{.epoch = 91, .members = {1}, .authority = 0};
constexpr std::array storage_targets{bayou::Lattice::Counter};
constexpr bayou::StableContribution increment{
    .authorization = bayou::Authorization::Unconditional, .target = 0, .value = 1};
constexpr bayou::Application<StorageState, StoragePayload> storage_app{
    .initial = {},
    .check = nullptr,
    .apply = [](StorageState& state, const StoragePayload& payload, const auto&) { state[0] += payload[0]; },
};
constexpr auto forget_storage = +[](void*, const StorageReplica::OperationType&) { return true; };

void flash_benchmark(std::uint32_t rounds) {
    esp_partition_t flash(4 * 4096);
    Samples compact, recover;
    for (std::uint32_t i = 1; i <= rounds; ++i) {
        auto log = Chronicler::load_or_create(&flash, 1, false);
        FlashJournal journal(log, storage_epoch.epoch);
        StorageReplica replica(storage_epoch, 0, storage_app, storage_targets, immediate, FlashJournal::persist,
                               &journal);
        require(recover.measure([&] { return journal.recover(replica); }), "recover durable flash history");
        require(replica.view()[0] == i - 1 && replica.compacted_count() == i - 1 && replica.stable_value(0) == i - 1,
                "flash recovery preserves exact state and stable total");
        auto submit = replica.submit({1}, i, increment);
        if (submit == Result::Full) {
            require(journal.checkpoint(replica) == WriteResult::Accepted, "rotate flash before append");
            submit = replica.submit({1}, i, increment);
        }

        require(submit == Result::Applied, "flash admission succeeds");
        auto commit = replica.commit(i);
        if (commit == Result::Full) {
            require(journal.checkpoint(replica) == WriteResult::Accepted, "rotate flash before commit");
            commit = replica.commit(i);
        }

        require(commit == Result::Applied, "flash commit succeeds");
        require(compact.measure([&] { return journal.compact(replica, i, forget_storage); }) == WriteResult::Accepted,
                "persist flash compaction");
        require(replica.retained_operations() == 0 && replica.committed_view()[0] == i &&
                    replica.stable_component(0, 0) == i,
                "flash checkpoint retires only durable records");
    }

    {
        auto log = Chronicler::load(&flash, 1, false);
        require(log.has_value(), "can reopen latest flash checkpoint");
        FlashJournal journal(*log, storage_epoch.epoch);
        StorageReplica replica(storage_epoch, 0, storage_app, storage_targets, immediate, FlashJournal::persist,
                               &journal);
        require(journal.recover(replica) && replica.view()[0] == rounds, "last flash checkpoint survives reopen");
    }

    std::cout << "{\"profile\":\"nor_journal\",\"rounds\":" << rounds << ",\"compact\":";
    compact.print();
    std::cout << ",\"recover\":";
    recover.print();
    std::cout << "}\n";
}

void flash_power_cut() {
    esp_partition_t baseline(4 * 4096);
    {
        auto log = Chronicler::create(&baseline, 1, false);
        FlashJournal journal(log, storage_epoch.epoch);
        StorageReplica replica(storage_epoch, 0, storage_app, storage_targets, immediate, FlashJournal::persist,
                               &journal);
        require(journal.recover(replica) && replica.submit({1}, 1, increment) == Result::Applied &&
                    replica.commit(1) == Result::Applied && replica.submit({1}, 2, increment) == Result::Applied,
                "prepare committed prefix with tentative suffix before interruption");
    }

    Samples recover;
    unsigned old_images = 0, new_images = 0;
    for (int cut = 0; cut < 15; ++cut) {
        auto flash = baseline;
        {
            auto log = Chronicler::load(&flash, 1, false);
            require(log.has_value(), "open interruption baseline");
            FlashJournal journal(*log, storage_epoch.epoch);
            StorageReplica replica(storage_epoch, 0, storage_app, storage_targets, immediate, FlashJournal::persist,
                                   &journal);
            require(journal.recover(replica), "recover interruption baseline");
            flash.writes_until_failure = cut;
            const auto outcome = journal.compact(replica, 1, forget_storage);
            require(outcome == WriteResult::Accepted || outcome == WriteResult::Fault, "inject one write failure");
            if (outcome == WriteResult::Fault)
                require(replica.compacted_count() == 0 && replica.retained_operations() == 2,
                        "failed checkpoint leaves live history intact");
        }

        flash.writes_until_failure = -1;
        auto log = Chronicler::load(&flash, 1, false);
        require(log.has_value(), "open flash after interruption");
        FlashJournal journal(*log, storage_epoch.epoch);
        StorageReplica replica(storage_epoch, 0, storage_app, storage_targets, immediate, FlashJournal::persist,
                               &journal);
        require(recover.measure([&] { return journal.recover(replica); }) && replica.view()[0] == 2 &&
                    replica.committed_view()[0] == 1 && replica.stable_value(0) == 2,
                "interrupted replacement recovers the complete committed and tentative state");
        if (replica.compacted_count() == 0 && replica.retained_operations() == 2)
            ++old_images;
        else if (replica.compacted_count() == 1 && replica.retained_operations() == 1)
            ++new_images;
        else
            require(false, "checkpoint is wholly old or wholly new");
    }

    require(old_images > 0 && new_images > 0, "exercise both outcomes of atomic replacement");
    std::cout << "{\"profile\":\"nor_power_cut\",\"old_images\":" << old_images << ",\"new_images\":" << new_images
              << ",\"recover\":";
    recover.print();
    std::cout << "}\n";
}

class TemporaryArchive {
  public:
    explicit TemporaryArchive(const std::filesystem::path& directory) {
        auto pattern = (directory / "archive-XXXXXX").string();
        require(::mkdtemp(pattern.data()) != nullptr, "create archive benchmark directory");
        path = std::filesystem::path(pattern) / "root";
    }

    ~TemporaryArchive() {
        std::error_code error;
        std::filesystem::remove_all(path.parent_path(), error);
    }

    std::filesystem::path path;
};

struct ArchiveLookup {
    ArchiveJournal& journal;
    static bool find(void* object, bayou::OperationId id, StorageReplica::OperationType& operation) {
        auto& self = *static_cast<ArchiveLookup*>(object);
        bool found = false;
        self.journal.archive_each([&](const auto& record, auto) {
            const auto* candidate = std::get_if<StorageReplica::OperationType>(&record);
            if (!candidate || candidate->id != id)
                return true;

            operation = *candidate;
            found = true;
            return false;
        });
        return found;
    }
};

void archive_benchmark(const std::filesystem::path& directory, std::uint32_t rounds, bool smoke) {
    TemporaryArchive archive(directory);
    constexpr auto file_limit = 4 * 1024 * 1024;
    Samples append, commit, compact, hot, cold, reopen;
    {
        bayou::RootArchiveFile file(archive.path, file_limit);
        ArchiveJournal journal(file, storage_epoch.epoch);
        StorageReplica replica(storage_epoch, 0, storage_app, storage_targets, immediate, ArchiveJournal::persist,
                               &journal);
        ArchiveLookup lookup{.journal = journal};
        replica.bind_archive_lookup(&ArchiveLookup::find, &lookup);
        require(journal.recover(replica), "initialize durable root archive");
        for (std::uint32_t i = 1; i <= rounds; ++i) {
            require(append.measure([&] { return replica.submit({1}, i, increment); }) == Result::Applied,
                    "archive admits exactly one operation");
            require(commit.measure([&] { return replica.commit(i); }) == Result::Applied, "archive commits admission");
            if (i == rounds) {
                for (int sample = 0; sample < (smoke ? 3 : 61); ++sample)
                    require(hot.measure([&] { return replica.stable_has({.origin = 0, .sequence = i}); }),
                            "retained proof is exact");
            }

            require(compact.measure([&] { return journal.compact(replica, i, forget_storage); }) ==
                        WriteResult::Accepted,
                    "persist archive compaction");
            require(replica.retained_operations() == 0 && replica.view()[0] == i && replica.stable_value(0) == i &&
                        replica.compacted_count() == i,
                    "archive totals survive retirement");
        }

        for (int sample = 0; sample < (smoke ? 3 : 61); ++sample)
            require(cold.measure([&] { return replica.stable_has({.origin = 0, .sequence = rounds}); }),
                    "exact proof from archive tail");

        require(!replica.stable_has({.origin = 0, .sequence = rounds + 1}),
                "no proof is invented for an unknown operation");
    }

    for (int sample = 0; sample < (smoke ? 3 : 11); ++sample) {
        bayou::RootArchiveFile file(archive.path, file_limit);
        ArchiveJournal journal(file, storage_epoch.epoch);
        StorageReplica replica(storage_epoch, 0, storage_app, storage_targets, immediate, ArchiveJournal::persist,
                               &journal);
        require(reopen.measure([&] { return journal.recover(replica); }) && replica.view()[0] == rounds &&
                    replica.stable_value(0) == rounds && replica.compacted_count() == rounds,
                "restore exact tail state from root archive");
    }

    std::cout << "{\"profile\":\"root_archive\",\"operations\":" << rounds << ",\"frames\":" << 3 * rounds
              << ",\"archive_bytes\":" << std::filesystem::file_size(archive.path)
              << ",\"file_limit_bytes\":" << file_limit << ",\"durable_append\":";
    append.print();
    std::cout << ",\"durable_commit\":";
    commit.print();
    std::cout << ",\"durable_compact\":";
    compact.print();
    std::cout << ",\"retained_proof\":";
    hot.print();
    std::cout << ",\"archive_tail_proof\":";
    cold.print();
    std::cout << ",\"recover\":";
    reopen.print();
    std::cout << "}\n";
}

} // namespace

int main(int argc, char** argv) {
    bool smoke = false;
    auto archive_dir = std::filesystem::temp_directory_path();
    for (int i = 1; i < argc; ++i) {
        const std::string_view argument = argv[i];
        if (argument == "--smoke")
            smoke = true;
        else if (argument == "--archive-dir" && i + 1 < argc)
            archive_dir = argv[++i];
        else
            require(false, "unknown benchmark argument");
    }
    flash_benchmark(smoke ? 20 : 1000);
    flash_power_cut();
    if (smoke)
        archive_benchmark(archive_dir, 4, true);
    else
        for (const auto count : {100, 1000, 10000})
            archive_benchmark(archive_dir, count, false);
}
