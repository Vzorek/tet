#pragma once

#include "bricks/tet/bayou/replica.hpp"
#include "bricks/tet/bayou_journal.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <system_error>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef ESP_PLATFORM
#include <sys/file.h>
#endif

namespace bricks::tet::bayou {

/**
 * Exclusive POSIX file for one root stream and epoch. The byte limit covers
 * the complete archive. If it blocks a pending commit or checkpoint, reopen
 * with a higher limit where space is available.
 *
 * On ESP-IDF (LittleFS through the VFS) there is no `flock`, `openat` or
 * directory fsync: one process owns the file system, and LittleFS commits a
 * new file's name when it creates it. Its `off_t` has 32 bits, so the byte
 * limit stays 64 KiB under 2 GiB, far above any flash partition.
 */
class RootArchiveFile {
  public:
    explicit RootArchiveFile(const std::filesystem::path& path,
                             std::uint32_t max_bytes = std::numeric_limits<std::uint32_t>::max())
        : m_max_bytes(max_bytes) {
#ifdef ESP_PLATFORM
        m_max_bytes = std::min<std::uint32_t>(m_max_bytes, std::numeric_limits<off_t>::max() - 0x10000);
        m_fd = ::open(path.c_str(), O_RDWR | O_CREAT, 0600);
        if (m_fd < 0)
            fail("open Bayou archive file");

        try {
            size();
        } catch (...) {
            ::close(m_fd);
            throw;
        }
#else
        const auto parent = path.has_parent_path() ? path.parent_path() : std::filesystem::path(".");
        const int directory = ::open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (directory < 0)
            fail("open Bayou archive directory");

        try {
            m_fd = ::openat(directory, path.filename().c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
            if (m_fd < 0)
                fail("open Bayou archive file");

            if (::flock(m_fd, LOCK_EX | LOCK_NB) < 0)
                fail("lock Bayou archive file");

            size();
            // The name must survive a crash along with the first acknowledged frame.
            sync(directory);
        } catch (...) {
            if (m_fd >= 0)
                ::close(m_fd);

            ::close(directory);
            throw;
        }

        ::close(directory);
#endif
    }

    ~RootArchiveFile() {
        ::close(m_fd);
    }

    RootArchiveFile(const RootArchiveFile&) = delete;
    RootArchiveFile& operator=(const RootArchiveFile&) = delete;

  private:
    friend class RootArchive;
    int m_fd = -1;
    std::uint32_t m_max_bytes;

    [[noreturn]] static void fail(const char* operation) {
        throw std::system_error(errno, std::generic_category(), operation);
    }

    static void sync(int fd) {
        while (::fsync(fd) < 0) {
            if (errno != EINTR)
                fail("sync Bayou archive");
        }
    }

    std::uint64_t size() const {
        struct stat info{};
        if (::fstat(m_fd, &info) < 0)
            fail("stat Bayou archive file");

        if (!S_ISREG(info.st_mode) || info.st_size < 0 || static_cast<std::uint64_t>(info.st_size) > m_max_bytes)
            throw std::runtime_error("invalid Bayou archive file");

        return static_cast<std::uint64_t>(info.st_size);
    }

    void read(std::uint64_t offset, std::span<std::uint8_t> bytes) const {
        while (!bytes.empty()) {
            const auto count = ::pread(m_fd, bytes.data(), bytes.size(), static_cast<off_t>(offset));
            if (count < 0 && errno == EINTR)
                continue;

            if (count < 0)
                fail("read Bayou archive file");

            if (count == 0)
                throw std::runtime_error("Bayou archive file was shortened");

            offset += count;
            bytes = bytes.subspan(count);
        }
    }

    void write(std::uint64_t offset, std::span<const std::uint8_t> bytes) const {
        while (!bytes.empty()) {
            const auto count = ::pwrite(m_fd, bytes.data(), bytes.size(), static_cast<off_t>(offset));
            if (count < 0 && errno == EINTR)
                continue;

            if (count < 0)
                fail("write Bayou archive file");

            if (count == 0)
                throw std::runtime_error("short Bayou archive write");

            offset += count;
            bytes = bytes.subspan(count);
        }
    }
};

/**
 * Root journal backend. Frames have a checked header and payload CRC. The
 * header includes its absolute file offset to detect misplaced frames.
 * A complete checkpoint accelerates replay while all original frames remain
 * available for historical lookups. Each scan uses one frame buffer and
 * takes time proportional to the history it visits.
 *
 * The record body is synced before publishing its commit marker. Recovery
 * can discard a structurally incomplete terminal frame. An ambiguous header
 * or marker, or corruption of a committed payload, fails recovery.
 */
class RootArchive {
  public:
    RootArchive(RootArchiveFile& file, BayouJournal::Limits limits) : m_file(file), m_limits(limits) {
        if (limits.max_record_bytes == 0 || limits.max_record_bytes > max_payload || limits.max_checkpoint_bytes == 0 ||
            limits.max_checkpoint_bytes > max_payload)
            throw std::invalid_argument("invalid Bayou root archive limits");
    }

    RootArchive(const RootArchive&) = delete;
    RootArchive& operator=(const RootArchive&) = delete;

    template <class Apply> void recover(Apply&& apply) {
        if (m_ready || m_fault)
            throw std::runtime_error("Bayou root archive requires a fresh owner");

        m_fault = true;
        const auto size = m_file.size();
        std::uint64_t checkpoint = 0;
        Frame frame;
        while (read_frame(m_end, size, frame)) {
            if (frame.checkpoint)
                checkpoint = m_end;

            m_end = frame.next;
        }

        if (m_end != size && ::ftruncate(m_file.m_fd, static_cast<off_t>(m_end)) < 0)
            RootArchiveFile::fail("trim torn Bayou archive frame");

        // A complete frame from a prior process may still be in the page cache.
        RootArchiveFile::sync(m_file.m_fd);

        try {
            for (auto offset = checkpoint; offset < m_end; offset = frame.next) {
                m_replay_end = offset;
                if (!read_frame(offset, m_end, frame))
                    throw std::runtime_error("incomplete Bayou archive recovery frame");

                apply(frame.checkpoint, frame.bytes());
            }
        } catch (...) {
            m_replay_end.reset();
            throw;
        }

        m_replay_end.reset();
        m_fault = false;
        m_ready = true;
    }

    template <class Visit> bool visit_history(Visit&& visit) const {
        check_readable();
        try {
            Frame frame;
            const auto horizon = m_replay_end.value_or(m_end);
            for (std::uint64_t offset = 0; offset < horizon; offset = frame.next) {
                if (!read_frame(offset, horizon, frame))
                    throw std::runtime_error("missing Bayou archive history");

                if (!visit(frame.checkpoint, frame.bytes()))
                    return false;
            }
        } catch (...) {
            m_fault = true;
            throw;
        }

        return true;
    }

    /** Initial context/setup for comparison with the selected checkpoint. */
    template <class Visit> void initial_frame(Visit&& visit) const {
        check_readable();
        if (m_end == 0)
            return;

        try {
            Frame frame;
            if (!read_frame(0, m_end, frame))
                throw std::runtime_error("missing initial Bayou archive frame");

            visit(frame.checkpoint, frame.bytes());
        } catch (...) {
            m_fault = true;
            throw;
        }
    }

    void append(std::span<const std::uint8_t> bytes) {
        write(bytes, false);
    }

    void checkpoint(std::span<const std::uint8_t> bytes) {
        write(bytes, true);
    }

  private:
    static constexpr std::size_t max_payload = 4079;
    static constexpr std::size_t header_size = 20;
    static constexpr std::array<std::uint8_t, 3> signature{'B', 'A', 2};
    static constexpr std::array<std::uint8_t, 8> commit_marker{'B', 'A', 'Y', 'O', 'U', 'E', 'N', 'D'};
#ifndef ESP_PLATFORM
    static_assert(sizeof(off_t) > sizeof(std::uint32_t));
#endif

    struct Frame {
        bool checkpoint;
        std::uint32_t length;
        std::uint64_t next;
        std::array<std::uint8_t, max_payload> payload;
        std::span<const std::uint8_t> bytes() const {
            return std::span(payload).first(length);
        }
    };

    RootArchiveFile& m_file;
    BayouJournal::Limits m_limits;
    std::uint64_t m_end = 0;
    bool m_ready = false;
    std::optional<std::uint64_t> m_replay_end;
    mutable bool m_fault = false;

    static std::uint32_t load(std::span<const std::uint8_t, 4> bytes) {
        std::uint32_t value = 0;
        for (unsigned i = 0; i < 4; ++i)
            value |= std::uint32_t{bytes[i]} << (8 * i);

        return value;
    }

    static void store(std::span<std::uint8_t, 4> bytes, std::uint32_t value) {
        for (unsigned i = 0; i < 4; ++i)
            bytes[i] = static_cast<std::uint8_t>(value >> (8 * i));
    }

    static std::uint32_t crc(std::span<const std::uint8_t> bytes) {
        std::uint32_t value = 0xffffffffu;
        for (auto byte : bytes) {
            value ^= byte;
            for (unsigned bit = 0; bit < 8; ++bit)
                value = (value >> 1) ^ ((value & 1u) ? 0xedb88320u : 0u);
        }

        return ~value;
    }

    std::size_t limit(bool checkpoint) const {
        return checkpoint ? m_limits.max_checkpoint_bytes : m_limits.max_record_bytes;
    }

    void check_readable() const {
        if (!m_replay_end && (!m_ready || m_fault))
            throw std::runtime_error("Bayou root archive unavailable");

        try {
            if (m_file.size() != m_end)
                throw std::runtime_error("Bayou root archive file changed");
        } catch (...) {
            m_fault = true;
            throw;
        }
    }

    bool read_frame(std::uint64_t offset, std::uint64_t end, Frame& frame) const {
        if (offset == end)
            return false;

        std::array<std::uint8_t, header_size> header;
        const auto available = end - offset;
        const auto head = std::span(header).first(std::min<std::uint64_t>(available, header_size));
        m_file.read(offset, head);
        const auto signature_bytes = std::min(head.size(), signature.size());
        if (!std::equal(signature.begin(), signature.begin() + signature_bytes, head.begin()) ||
            (head.size() >= 4 && head[3] > 1))
            throw std::runtime_error("invalid Bayou archive frame signature");

        if (head.size() < header_size)
            return false;

        if (load(std::span(header).subspan<8, 4>()) != offset ||
            load(std::span(header).subspan<16, 4>()) != crc(head.first(16)))
            throw std::runtime_error("corrupt Bayou archive frame header");

        frame.checkpoint = header[3] != 0;
        frame.length = load(std::span(header).subspan<4, 4>());
        if (frame.length == 0 || frame.length > limit(frame.checkpoint))
            throw std::runtime_error("invalid Bayou archive frame length");

        const auto body_size = header_size + frame.length;
        const auto frame_size = body_size + commit_marker.size();
        if (available < body_size)
            return false;

        std::array<std::uint8_t, commit_marker.size()> trailer{};
        const auto marker_bytes = std::min<std::uint64_t>(available - body_size, trailer.size());
        m_file.read(offset + body_size, std::span(trailer).first(marker_bytes));
        if (trailer != commit_marker) {
            // A crash during marker publication may leave only its prefix,
            // including zero-filled bytes in an extended final block.
            const auto mismatch = std::mismatch(trailer.begin(), trailer.end(), commit_marker.begin()).first;
            if (available <= frame_size && std::all_of(mismatch, trailer.end(), [](auto byte) { return byte == 0; }))
                return false;

            throw std::runtime_error("invalid Bayou archive commit marker");
        }

        m_file.read(offset + header_size, std::span(frame.payload).first(frame.length));
        if (load(std::span(header).subspan<12, 4>()) != crc(frame.bytes()))
            throw std::runtime_error("corrupt Bayou archive frame payload");

        frame.next = offset + frame_size;
        return true;
    }

    void write(std::span<const std::uint8_t> bytes, bool checkpoint) {
        if (!m_ready || m_fault)
            throw std::runtime_error("recover Bayou root archive before writing");

        if (bytes.empty() || bytes.size() > limit(checkpoint))
            throw std::runtime_error("Bayou root archive frame exceeds configured limit");

        const auto next = m_end + header_size + bytes.size() + commit_marker.size();
        if (next > m_file.m_max_bytes)
            throw BayouJournal::CapacityError();

        m_fault = true;
        if (m_file.size() != m_end)
            throw std::runtime_error("Bayou archive file changed");

        std::array<std::uint8_t, header_size> header;
        std::copy(signature.begin(), signature.end(), header.begin());
        header[3] = checkpoint ? 1 : 0;
        store(std::span(header).subspan<4, 4>(), bytes.size());
        store(std::span(header).subspan<8, 4>(), m_end);
        store(std::span(header).subspan<12, 4>(), crc(bytes));
        store(std::span(header).subspan<16, 4>(), crc(std::span(header).first<16>()));

        m_file.write(m_end, header);
        m_file.write(m_end + header_size, bytes);
        RootArchiveFile::sync(m_file.m_fd);
        m_file.write(m_end + header_size + bytes.size(), commit_marker);
        RootArchiveFile::sync(m_file.m_fd);
        m_end = next;
        m_fault = false;
    }
};

/**
 * DeltaScheduler store for a root with a bounded hot replica. Historical
 * lookups stream the archive in admission order. A pointer to a cold
 * operation remains valid until the next operation lookup on this store.
 */
template <class Replica, class Journal> class ArchivedStore {
  public:
    using OperationType = typename Replica::OperationType;

    ArchivedStore(Replica& replica, const Journal& journal) : m_replica(replica), m_journal(journal) {}

    auto progress() const {
        require_archive();
        return m_replica.progress();
    }

    auto latest_seal(Origin origin) const {
        require_archive();
        return m_replica.latest_seal(origin);
    }

    const OperationType* operation(OperationId id) const {
        require_archive();
        if (const auto* hot = m_replica.operation(id))
            return hot;

        if (!retired(id))
            return nullptr;

        m_cold_operation = find<OperationType>([&](const auto& operation) { return operation.id == id; });
        if (!m_cold_operation)
            missing_history();

        return &*m_cold_operation;
    }

    std::optional<OperationId> committed_id(std::uint32_t position) const {
        const auto commit = committed(position);
        return commit ? std::optional(commit->id) : std::nullopt;
    }

    std::optional<Commit> committed(std::uint32_t position) const {
        require_archive();
        if (position >= m_replica.compacted_count())
            return m_replica.committed(position);

        const auto commit = find<Commit>([&](const auto& event) { return event.position == position; });
        if (!commit)
            missing_history();

        return commit;
    }

    Result receive(const OperationType& event, std::uint32_t now) {
        if (m_fault)
            return Result::JournalFault;

        try {
            if (!retired(event.id))
                return m_replica.receive(event, now);

            const auto* original = operation(event.id);
            return *original == event ? m_replica.accept_archived_duplicate(now) : Result::Invalid;
        } catch (const HardError&) {
            throw; // The game's logic failed, not the archive.
        } catch (...) {
            return Result::JournalFault;
        }
    }

    Result receive(Commit event, std::uint32_t now) {
        if (m_fault)
            return Result::JournalFault;

        if (event.position >= m_replica.compacted_count())
            return m_replica.receive(event, now);

        try {
            return committed(event.position) == event ? m_replica.accept_archived_duplicate(now) : Result::Invalid;
        } catch (...) {
            return Result::JournalFault;
        }
    }

    Result receive(Watermark event, std::uint32_t now) {
        if (m_fault)
            return Result::JournalFault;

        const auto& seals = m_replica.compaction().seals;
        if (event.origin >= seals.size() || event.timestamp == 0 || event.timestamp > seals[event.origin].timestamp)
            return m_replica.receive(event, now);

        try {
            const auto original = find<Watermark>(
                [&](const auto& seal) { return seal.origin == event.origin && seal.timestamp == event.timestamp; });
            return original == event ? m_replica.accept_archived_duplicate(now) : Result::Invalid;
        } catch (...) {
            return Result::JournalFault;
        }
    }

    static bool lookup(void* context, OperationId id, OperationType& result) {
        const auto& store = *static_cast<const ArchivedStore*>(context);
        const auto* original = store.operation(id);
        if (!original)
            return false;

        result = *original;
        return true;
    }

    static bool can_forget(void* context, const OperationType& event) {
        const auto& store = *static_cast<const ArchivedStore*>(context);
        try {
            const auto original =
                store.template find<OperationType>([&](const auto& operation) { return operation.id == event.id; });
            return original == event;
        } catch (...) {
            return false;
        }
    }

  private:
    Replica& m_replica;
    const Journal& m_journal;
    mutable std::optional<OperationType> m_cold_operation;
    mutable bool m_fault = false;

    bool retired(OperationId id) const {
        const auto& sequences = m_replica.compaction().retired_sequences;
        return id.origin < sequences.size() && id.sequence != 0 && id.sequence <= sequences[id.origin];
    }

    void require_archive() const {
        if (m_fault)
            throw std::runtime_error("Bayou root archive lookup failed");
    }

    [[noreturn]] void missing_history() const {
        m_fault = true;
        throw std::runtime_error("missing record in Bayou root archive");
    }

    template <class Event, class Match> std::optional<Event> find(Match&& match) const {
        require_archive();
        std::optional<Event> found;
        try {
            m_journal.archive_each([&](const auto& record, std::uint32_t) {
                if (const auto* event = std::get_if<Event>(&record); event && match(*event)) {
                    found = *event;
                    return false;
                }

                return true;
            });
        } catch (...) {
            m_fault = true;
            throw;
        }

        return found;
    }
};

} // namespace bricks::tet::bayou
