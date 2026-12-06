#include "bricks/tet/bayou/delta.hpp"
#include "bricks/tet/bayou/journal.hpp"
#include "bricks/tet/bayou/root_archive.hpp"

#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <source_location>
#include <vector>

namespace {

namespace bayou = bricks::tet::bayou;
using bayou::Result;
using bayou::WriteResult;
using bricks::tet::BayouJournal;

void require(bool condition, const char* message, std::source_location where = std::source_location::current()) {
    if (condition)
        return;

    std::cerr << where.file_name() << ':' << where.line() << ": " << message << '\n';
    std::abort();
}

class TempDirectory {
  public:
    TempDirectory() {
        auto pattern = (std::filesystem::temp_directory_path() / "bayou-root-XXXXXX").string();
        require(::mkdtemp(pattern.data()) != nullptr, "create archive test directory");
        path = pattern;
    }

    ~TempDirectory() {
        std::filesystem::remove_all(path);
    }

    std::filesystem::path path;
};

template <class Error, class Function> void expect_failure(Function&& run) {
    try {
        run();
    } catch (const Error&) {
        return;
    }

    require(false, "expected archive failure");
}

void frame_recovery() {
    const TempDirectory dir;
    const auto path = dir.path / "root";
    const std::array<std::uint8_t, 4> op{1, 2, 3, 4};
    const std::array<std::uint8_t, 3> checkpoint{5, 6, 7};
    const std::array<std::uint8_t, 5> suffix{8, 9, 10, 11, 12};
    std::uintmax_t checkpoint_end;
    {
        bayou::RootArchiveFile file(path);
        expect_failure<std::system_error>([&] { bayou::RootArchiveFile second(path); });
        bayou::RootArchive archive(file, {.max_record_bytes = 64, .max_checkpoint_bytes = 128});
        archive.recover([](bool, auto) { require(false, "empty archive"); });
        archive.append(op);
        archive.checkpoint(checkpoint);
        checkpoint_end = std::filesystem::file_size(path);
        archive.append(suffix);
    }

    const auto frame_size = std::filesystem::file_size(path) - checkpoint_end;
    for (std::uintmax_t length = 1; length < frame_size; ++length) {
        const auto torn = dir.path / std::to_string(length);
        std::filesystem::copy_file(path, torn);
        std::filesystem::resize_file(torn, checkpoint_end + length);
        bayou::RootArchiveFile file(torn);
        bayou::RootArchive archive(file, {.max_record_bytes = 64, .max_checkpoint_bytes = 128});
        unsigned recovered = 0;
        archive.recover([&](bool is_checkpoint, auto bytes) {
            require(is_checkpoint && std::ranges::equal(bytes, checkpoint), "recover latest complete checkpoint");
            ++recovered;
        });
        require(recovered == 1, "ignore incomplete final append");
        require(std::filesystem::file_size(torn) == checkpoint_end, "trim incomplete append before writing");
        archive.append(suffix);

        unsigned visited = 0;
        require(archive.visit_history([&](bool is_checkpoint, auto bytes) {
            const std::array<std::span<const std::uint8_t>, 3> original{op, checkpoint, suffix};
            require(visited < original.size() && std::ranges::equal(original[visited], bytes) &&
                        is_checkpoint == (visited == 1),
                    "archive preserves original frames");
            ++visited;
            return true;
        }) && visited == 3,
                "all frames retained after truncation and append");
    }

    constexpr std::size_t header_size = 20;
    constexpr std::size_t marker_size = 8;
    const auto marker_offset = checkpoint_end + header_size + suffix.size();
    for (std::size_t written = 0; written < marker_size; ++written) {
        const auto staged = dir.path / ("staged-" + std::to_string(written));
        std::filesystem::copy_file(path, staged);
        {
            std::fstream bytes(staged, std::ios::in | std::ios::out | std::ios::binary);
            bytes.seekp(marker_offset + written);
            const std::array<char, marker_size> zeros{};
            bytes.write(zeros.data(), marker_size - written);
            if (written == 0) {
                // A pre-sync body can have its full length and incomplete payload.
                bytes.seekp(checkpoint_end + header_size);
                bytes.put(0);
            }

            require(bytes.good(), "write staged fault image");
        }

        bayou::RootArchiveFile file(staged);
        bayou::RootArchive archive(file, {.max_record_bytes = 64, .max_checkpoint_bytes = 128});
        unsigned recovered = 0;
        archive.recover([&](bool is_checkpoint, auto) {
            require(is_checkpoint, "frame needs a complete marker before replay");
            ++recovered;
        });
        require(recovered == 1 && std::filesystem::file_size(staged) == checkpoint_end,
                "truncate recognizable full-length staged tail");
    }

    {
        bayou::RootArchiveFile file(path);
        bayou::RootArchive archive(file, {.max_record_bytes = 64, .max_checkpoint_bytes = 128});
        unsigned replayed = 0;
        archive.recover([&](bool is_checkpoint, auto bytes) {
            require(is_checkpoint ? std::ranges::equal(bytes, checkpoint) : std::ranges::equal(bytes, suffix),
                    "replay selected checkpoint and suffix");
            archive.initial_frame([&](bool initial_checkpoint, auto initial_bytes) {
                require(!initial_checkpoint && std::ranges::equal(initial_bytes, op), "read the original frame");
            });
            unsigned visible = 0;
            require(archive.visit_history([&](bool historical_checkpoint, auto historical_bytes) {
                require(historical_checkpoint ? std::ranges::equal(historical_bytes, checkpoint)
                                              : std::ranges::equal(historical_bytes, op),
                        "history excludes current and future frames");
                ++visible;
                return true;
            }) && visible == replayed + 1,
                    "history horizon is the start of the replay frame");
            ++replayed;
        });
        require(replayed == 2, "recover both complete frames");
    }

    for (const auto offset :
         std::array<std::uintmax_t, 4>{4, header_size, checkpoint_end + header_size, marker_offset + 2}) {
        const auto corrupted = dir.path / ("corrupt-" + std::to_string(offset));
        std::filesystem::copy_file(path, corrupted);
        {
            std::fstream bytes(corrupted, std::ios::in | std::ios::out | std::ios::binary);
            bytes.seekg(offset);
            const auto prior = bytes.get();
            bytes.seekp(offset);
            bytes.put(static_cast<char>(prior ^ 0x80));
        }

        const auto prior_size = std::filesystem::file_size(corrupted);
        bayou::RootArchiveFile file(corrupted);
        bayou::RootArchive archive(file, {.max_record_bytes = 64, .max_checkpoint_bytes = 128});
        expect_failure<std::runtime_error>(
            [&] { archive.recover([](bool, auto) { require(false, "corruption must precede replay"); }); });
        require(std::filesystem::file_size(corrupted) == prior_size, "corruption must preserve archive");
    }

    {
        const auto interior = dir.path / "staged-interior";
        std::filesystem::copy_file(path, interior);
        {
            std::fstream bytes(interior, std::ios::in | std::ios::out | std::ios::binary);
            bytes.seekp(header_size + op.size());
            const std::array<char, marker_size> zeros{};
            bytes.write(zeros.data(), zeros.size());
        }

        bayou::RootArchiveFile file(interior);
        bayou::RootArchive archive(file, {.max_record_bytes = 64, .max_checkpoint_bytes = 128});
        expect_failure<std::runtime_error>([&] { archive.recover([](bool, auto) {}); });
        require(std::filesystem::file_size(interior) == std::filesystem::file_size(path),
                "an incomplete interior marker must preserve the file");
    }

    bayou::RootArchiveFile limited(dir.path / "limited", 32);
    bayou::RootArchive archive(limited, {.max_record_bytes = 64, .max_checkpoint_bytes = 128});
    archive.recover([](bool, auto) {});
    archive.append(op);
    expect_failure<BayouJournal::CapacityError>([&] { archive.append(suffix); });
    unsigned retained = 0;
    archive.visit_history([&](bool, auto bytes) {
        require(std::ranges::equal(bytes, op), "capacity refusal retains original frame");
        ++retained;
        return true;
    });
    require(retained == 1, "refused frame is never visible");
}

void checkpoints_preserve_original_setup() {
    const TempDirectory dir;
    const auto path = dir.path / "root";
    using Payload = std::array<std::uint8_t, 1>;
    using Replica = bayou::Replica<std::uint32_t, Payload, 1, 3>;
    using Journal = bayou::NativeJournal<1, 1, 192, 4, bayou::RootArchive>;
    constexpr bayou::Epoch<1> epoch{.epoch = 42, .members = {101}, .authority = 0};
    constexpr bayou::Application<std::uint32_t, Payload> application{
        .initial = 0,
        .check = nullptr,
        .apply = [](std::uint32_t& state, const Payload& payload, const auto&) { state += payload.front(); },
    };
    constexpr bayou::CommitPolicy policy{.select = bayou::CommitPolicy::timeout_only, .timeout = 0};
    const auto install = [](Replica& replica, auto bytes) {
        return bytes[0] <= 10 && replica.initialize(bytes[0], std::span<const std::uint32_t, 0>{});
    };
    const auto retain = [](void*, const Replica::OperationType&) { return true; };
    {
        bayou::RootArchiveFile file(path);
        Journal journal(file, epoch.epoch);
        Replica replica(epoch, 0, application, {}, policy, Journal::persist, &journal);
        require(journal.recover(
                    replica,
                    [](auto bytes) {
                        bytes[0] = 2;
                        return true;
                    },
                    install),
                "save the original setup at the start of the archive");
        require(replica.submit({1}, 1) == Result::Applied && replica.commit(1) == Result::Applied &&
                    journal.compact(replica, 1, retain) == WriteResult::Accepted,
                "write a compact checkpoint with the same setup");
    }

    {
        bayou::RootArchiveFile file(path);
        Journal journal(file, epoch.epoch);
        Replica replica(epoch, 0, application, {}, policy, Journal::persist, &journal);
        require(journal.recover(
                    replica, [](auto) { return false; }, install) &&
                    replica.view() == 3,
                "a compact checkpoint with the original setup recovers");
    }

    {
        bayou::RootArchiveFile file(path);
        bayou::RootArchive archive(file, {.max_record_bytes = 192, .max_checkpoint_bytes = 192});
        std::vector<std::uint8_t> image;
        archive.recover([&](bool checkpoint, auto bytes) {
            require(checkpoint && bytes.front() == 4, "read the latest compact checkpoint");
            image.assign(bytes.begin(), bytes.end());
        });
        constexpr std::size_t first_setup_word = 8 + 4 + 2;
        require(image.at(first_setup_word) == 2, "locate the original setup value");
        image[first_setup_word] = 3;
        archive.checkpoint(image);
    }

    {
        bayou::RootArchiveFile file(path);
        Journal journal(file, epoch.epoch);
        Replica replica(epoch, 0, application, {}, policy, Journal::persist, &journal);
        bool installed = false;
        require(!journal.recover(
                    replica, [](auto) { return false; },
                    [&](auto& owner, auto words) {
                        installed = true;
                        return install(owner, words);
                    }) &&
                    !installed,
                "reject a CRC-valid checkpoint with different setup before installing it");
    }
}

void repair_from_cold_history() {
    const TempDirectory dir;
    const auto path = dir.path / "root";
    using Payload = std::array<std::uint8_t, 1>;
    using RootReplica = bayou::Replica<std::uint32_t, Payload, 2, 3, 1>;
    using PeerReplica = bayou::Replica<std::uint32_t, Payload, 2, 32, 1>;
    using Journal = bayou::NativeJournal<2, 1, 512, 0, bayou::RootArchive>;
    constexpr bayou::Epoch<2> epoch{.epoch = 42, .members = {101, 202}, .authority = 0};
    constexpr bayou::Application<std::uint32_t, Payload> application{
        .initial = 0,
        .check = nullptr,
        .apply = [](std::uint32_t& state, const Payload& payload, const auto&) { state += payload.front(); },
    };
    constexpr bayou::CommitPolicy policy{.select = bayou::CommitPolicy::timeout_only, .timeout = 0};
    constexpr std::array targets{bayou::Lattice::Counter};
    constexpr bayou::StableContribution first_effect{
        .authorization = bayou::Authorization::Unconditional, .target = 0, .value = 1};
    constexpr bayou::StableContribution old_proof{
        .authorization = bayou::Authorization::Stable,
        .target = 0,
        .value = 1,
        .threshold = bayou::no_target,
        .threshold_value = 0,
        .requires_id = {.origin = 0, .sequence = 1},
    };
    constexpr std::uint32_t count = 18;
    RootReplica::OperationType first;

    {
        bayou::RootArchiveFile file(path);
        Journal journal(file, epoch.epoch);
        RootReplica replica(epoch, 0, application, targets, policy, Journal::persist, &journal);
        bayou::ArchivedStore store(replica, journal);
        replica.bind_archive_lookup(decltype(store)::lookup, &store);
        require(journal.recover(replica), "empty root recovery");
        for (std::uint32_t now = 1; now <= count; ++now) {
            require(replica.submit({now}, now, now == 1 ? first_effect : bayou::StableContribution{}) ==
                        Result::Applied,
                    "admit durable original operation");
            if (now == 1)
                first = *replica.operation({.origin = 0, .sequence = 1});

            require(replica.commit(now) == Result::Applied, "admit durable commit");
            require(journal.compact(replica, now, decltype(store)::can_forget, &store) == WriteResult::Accepted,
                    "archive-backed compaction");
            require(replica.retained_operations() == 0, "bounded hot history");
        }

        require(replica.submit({count + 1}, count + 1, old_proof) == Result::Applied, "record after last checkpoint");
    }

    bayou::RootArchiveFile file(path);
    Journal journal(file, epoch.epoch);
    RootReplica root(epoch, 0, application, targets, policy, Journal::persist, &journal);
    bayou::ArchivedStore store(root, journal);
    root.bind_archive_lookup(decltype(store)::lookup, &store);
    require(journal.recover(root), "restart after multiple compactions");
    require(root.progress().committed == count && root.retained_operations() == 1, "restore snapshot and suffix");
    require(root.stable_value(0) == 2, "suffix replay recovers an exact proof from archive");
    require(store.operation({.origin = 0, .sequence = 1}) && *store.operation({.origin = 0, .sequence = 1}) == first,
            "archive preserves exact first payload");
    require(store.committed_id(0) == first.id, "archive preserves exact first commit");
    require(store.receive(first, count + 1) == Result::Duplicate, "credit exact old operation");
    auto conflict = first;
    ++conflict.payload.front();
    require(store.receive(conflict, count + 1) == Result::Invalid, "reject same-id payload conflict");
    require(store.receive(bayou::Commit{.position = 0, .id = {.origin = 0, .sequence = 2}}, count + 1) ==
                Result::Invalid,
            "reject old commit conflict");

    PeerReplica peer(epoch, 1, application, targets, policy);
    bayou::DeltaScheduler<2, 1> sender(epoch.epoch, 0, {.minimum_ms = 1, .heartbeat_ms = 5, .jitter_ms = 0});
    bayou::DeltaScheduler<2, 1> receiver(epoch.epoch, 1, {.minimum_ms = 1, .heartbeat_ms = 5, .jitter_ms = 0});
    require(sender.observe(1) && receiver.observe(0), "discover peer links");
    std::array<std::uint8_t, decltype(sender)::max_packet_bytes> packet{};
    for (std::uint32_t now = count + 1; now < count + 1000 && peer.progress().committed < count; ++now) {
        if (const auto datagram = sender.poll(store, now, packet))
            receiver.receive(peer, 0, now, std::span(packet).first(datagram->bytes));

        if (const auto datagram = receiver.poll(peer, now, packet))
            sender.receive(store, 1, now, std::span(packet).first(datagram->bytes));
    }

    require(peer.progress().committed == count && peer.committed_view() == root.committed_view(),
            "a late device repairs missing original operations and commit positions");
}

} // namespace

int main() {
    frame_recovery();
    checkpoints_preserve_original_setup();
    repair_from_cold_history();
}
