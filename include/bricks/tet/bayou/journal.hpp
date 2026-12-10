#pragma once

#include "bricks/tet/bayou/replica.hpp"
#include "bricks/tet/bayou_journal.hpp"
#include "bricks/tet/codec.hpp"
#include "bricks/tet/hardware.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <variant>

namespace bricks::tet::bayou {

namespace journal_detail {

/// A state a compact checkpoint stores as it is: a word, words, or a class's state bytes.
template <class State> struct IsFixedState : std::false_type {};
template <> struct IsFixedState<std::uint32_t> : std::true_type {};
template <std::size_t Size> struct IsFixedState<std::array<std::uint32_t, Size>> : std::true_type {};
template <std::size_t Size> struct IsFixedState<std::array<std::uint8_t, Size>> : std::true_type {};

/// A class's state bytes as `compaction_fields` hands them over: written as they are.
template <class Field> struct IsStateBytes : std::false_type {};
template <class Byte, std::size_t Size> struct IsStateBytes<std::span<Byte, Size>> : std::true_type {};

template <class Replica>
concept CompactReplica = requires(typename Replica::Compaction compaction) {
    requires IsFixedState<decltype(compaction.committed_state)>::value;
};

} // namespace journal_detail

/**
 * Persist native records and receipt clocks through a journal backend.
 * Each checkpoint contains a complete bounded replica image in one record.
 * Admission accounts for the complete image before acknowledging any record: both the current image and the compact
 * checkpoint that would replace it, each with the commits still owed to its operations, must fit one record.
 *
 * A failed recovery may have staged a prefix in the caller's fresh replica.
 * Discard that replica; expose it to live callers only after successful recovery.
 */
template <std::size_t Members, std::size_t PayloadBytes, std::size_t CheckpointBytes = 4079, std::size_t SetupBytes = 0,
          class Backend = BayouJournal>
class NativeJournal {
    using Codec = PacketCodec<Members, PayloadBytes>;
    /// The image of a journal never compacted; a compacted image is `compact_format`.
    static constexpr std::uint8_t initial_format = SetupBytes == 0 ? 1 : 2;
    static constexpr std::uint8_t compact_format = SetupBytes == 0 ? 3 : 4;
    static constexpr std::size_t header_bytes = 6;
    static constexpr std::size_t context_bytes = 8 + 4 * Members;
    /// The setup prefix: a u16 count of its 4-byte words, then its bytes.
    static constexpr std::size_t setup_bytes = SetupBytes == 0 ? 0 : 2 + SetupBytes;
    static constexpr std::size_t prefix_bytes = context_bytes + setup_bytes;
    static constexpr std::size_t record_bytes =
        std::min(CheckpointBytes, Codec::max_packet_bytes + header_bytes + context_bytes);
    // Packet tag and origin are bytes. Epoch, position and sequence are varints.
    static constexpr std::size_t commit_bytes = header_bytes + Codec::max_commit_bytes;
    static_assert(SetupBytes % 4 == 0 && SetupBytes <= 4079);
    static_assert(CheckpointBytes > prefix_bytes + header_bytes && CheckpointBytes <= 4079);

  public:
    using RecordType = Record<typename Codec::Payload, Members>;

    /// Worst-case image bytes of one retained operation, one retained seal, and the reserve for one pending commit.
    static constexpr std::size_t max_operation_record_bytes = header_bytes + Codec::max_operation_bytes;
    static constexpr std::size_t max_seal_record_bytes = header_bytes + Codec::max_watermark_bytes;
    static constexpr std::size_t max_commit_reserve_bytes = commit_bytes;

    /// Bytes of the compact-checkpoint fields for a state of `state_bytes`, as `compaction_fields` writes them.
    static constexpr std::size_t compaction_bytes(std::size_t state_bytes, std::size_t targets) {
        return state_bytes + 4 * 6 + 4 * 5 * Members + targets * (8 + 4 * Members);
    }

    /**
     * Operations admission accepts however large they are: how many worst-case operations one compact checkpoint
     * holds with the prefix, the compaction fields, `seals` retained seals, and per operation its record, with a payload
     * of `payload_bytes`, plus the reserve for its future commit. Admission counts real sizes, so smaller operations fit
     * in greater number.
     */
    static constexpr std::size_t worst_case_operations(std::size_t state_bytes, std::size_t targets,
                                                       std::size_t seals,
                                                       std::size_t payload_bytes = Codec::max_payload_bytes) {
        const auto fixed = prefix_bytes + compaction_bytes(state_bytes, targets) + seals * max_seal_record_bytes;
        if (fixed >= CheckpointBytes)
            return 0;

        return (CheckpointBytes - fixed) /
               (header_bytes + Codec::operation_bytes(payload_bytes) + max_commit_reserve_bytes);
    }

    template <class Source>
    NativeJournal(Source& log, std::uint32_t epoch)
        : m_journal(log, {record_bytes, CheckpointBytes}), m_codec(epoch), m_epoch(epoch) {}

    NativeJournal(const NativeJournal&) = delete;
    NativeJournal& operator=(const NativeJournal&) = delete;
    NativeJournal(NativeJournal&&) = delete;
    NativeJournal& operator=(NativeJournal&&) = delete;

    static WriteResult persist(void* context, const RecordType& record, std::uint32_t now) {
        return static_cast<NativeJournal*>(context)->append(record, now);
    }

    /// Whether `persist` would take the record now as far as the image is concerned; it writes nothing.
    static bool room(void* context, const RecordType& record, std::uint32_t now) {
        Staged staged;
        return static_cast<NativeJournal*>(context)->stage(record, now, staged) != WriteResult::Full;
    }

    template <class ReplicaType>
    bool recover(ReplicaType& replica)
        requires(SetupBytes == 0)
    {
        return recover_impl(replica, nullptr, nullptr);
    }

    /**
     * Resolve setup on an empty journal. Install the persisted bytes before
     * replay on subsequent boots. The caller validates and installs the
     * application-specific layout in the pristine replica.
     */
    template <class ReplicaType, class Resolve, class Install>
    bool recover(ReplicaType& replica, Resolve&& resolve, Install&& install)
        requires(SetupBytes > 0)
    {
        return recover_impl(replica, resolve, install);
    }

  private:
    template <class ReplicaType, class Resolve, class Install>
    bool recover_impl(ReplicaType& replica, Resolve&& resolve, Install&& install) {
        if (m_owner || m_fault || !replica.pristine() || replica.epoch().epoch != m_epoch)
            return false;

        m_context = context_for(replica.epoch(), replica.local_origin());
        if constexpr (journal_detail::CompactReplica<ReplicaType>)
            m_compaction_bytes = encoded_compaction_bytes<typename ReplicaType::Compaction>();

        m_fault = true;
        try {
            m_journal.recover([&](bool checkpoint, std::span<const std::uint8_t> bytes) {
                if (bytes.size() > CheckpointBytes - m_image_bytes)
                    throw std::runtime_error("Bayou native image exceeds checkpoint budget");

                auto remaining = bytes;
                bool compact = false;
                if (checkpoint || m_image_bytes == 0) {
                    if (remaining.size() < prefix_bytes)
                        throw std::runtime_error("Truncated Bayou native journal context");

                    compact = checkpoint && remaining.front() == compact_format;
                    if (!matches_context(remaining, compact))
                        throw std::runtime_error("Bayou native journal identity mismatch");

                    if constexpr (SetupBytes > 0) {
                        if (!checkpoint || !decode_setup(remaining.subspan(context_bytes, setup_bytes)) ||
                            !matches_archived_setup() ||
                            !install(replica, std::span<const std::uint8_t, SetupBytes>(m_setup)))
                            throw std::runtime_error("Invalid Bayou native setup");
                    } else if (checkpoint && !matches_archived_admission()) {
                        throw std::runtime_error("Invalid initial Bayou archive admission");
                    }

                    remaining = remaining.subspan(prefix_bytes);
                    m_archive_identity_ready = true;
                }

                if (checkpoint)
                    m_compact_image = compact;

                if (compact) {
                    if constexpr (journal_detail::CompactReplica<ReplicaType>) {
                        typename ReplicaType::Compaction snapshot;
                        if (!decode_compaction(snapshot, remaining) || !replica.restore_compaction(snapshot))
                            throw std::runtime_error("Invalid Bayou native compact checkpoint");
                    } else {
                        throw std::runtime_error("Unsupported Bayou native compact checkpoint");
                    }
                }

                if (remaining.empty() && !compact && (SetupBytes == 0 || !checkpoint))
                    throw std::runtime_error("Missing Bayou native record");
                while (!remaining.empty()) {
                    const auto unread = remaining.size();
                    const auto [packet, now] = decode_record(remaining);
                    if (!checkpoint && !remaining.empty())
                        throw std::runtime_error("Multiple records in a Bayou native journal frame");

                    const auto result = std::visit(
                        [&](const auto& value) {
                            using Value = std::decay_t<decltype(value)>;
                            if constexpr (std::is_same_v<Value, Progress<Members>>)
                                return Result::Invalid;

                            else
                                return replica.restore(RecordType{value}, now);
                        },
                        packet);
                    if (result != Result::Applied)
                        throw std::runtime_error("Bayou native replay rejected a committed record");

                    m_last_record_time = now;
                    if (const auto* operation = std::get_if<typename Codec::Record>(&packet)) {
                        ++m_pending_commits;
                        m_reserve_bytes += commit_reserve(operation->id);
                    } else if (const auto* commit = std::get_if<Commit>(&packet)) {
                        const auto owed = commit_reserve(commit->id);
                        if (m_pending_commits == 0 || m_reserve_bytes < owed)
                            throw std::runtime_error("Bayou native commit lacks a pending operation");

                        --m_pending_commits;
                        m_reserve_bytes -= owed;
                        m_commit_bytes += unread - remaining.size();
                    }
                }

                if constexpr (journal_detail::CompactReplica<ReplicaType>) {
                    if (compact) {
                        replica.finish_compaction_restore();
                        m_last_record_time = std::max(m_last_record_time, replica.compaction().now);
                    }
                }

                m_image_bytes += bytes.size();
                if (!fits_image(m_image_bytes, m_reserve_bytes))
                    throw std::runtime_error("Bayou native image lacks pending commit reserve");
            });
            if constexpr (SetupBytes > 0) {
                if (m_image_bytes == 0) {
                    if (!resolve(std::span<std::uint8_t, SetupBytes>(m_setup)) ||
                        !install(replica, std::span<const std::uint8_t, SetupBytes>(m_setup)))
                        return false;

                    write_prefix(m_scratch);
                    m_journal.checkpoint(std::span(m_scratch).first(prefix_bytes));
                    m_image_bytes = prefix_bytes;
                }
            }
        } catch (const HardError&) {
            m_archive_identity_ready = false;
            throw; // The game's logic failed as it replayed, not the journal.
        } catch (...) {
            m_archive_identity_ready = false;
            return false;
        }

        m_archive_identity_ready = false;
        m_fault = false;
        m_owner = std::addressof(replica);
        return true;
    }

  public:
    template <class ReplicaType> WriteResult checkpoint(const ReplicaType& replica) noexcept {
        if (!m_owner || m_fault || m_owner != std::addressof(replica))
            return WriteResult::Fault;

        try {
            std::size_t used = m_image_bytes == 0 ? 0 : prefix_bytes;
            const auto buffer = std::span(m_scratch);
            if (used != 0) {
                write_prefix(buffer);
                if constexpr (journal_detail::CompactReplica<ReplicaType>) {
                    if (replica.has_compaction()) {
                        buffer.front() = compact_format;
                        auto body = buffer.subspan(used);
                        if (!encode_compaction(replica.compaction(), body)) {
                            m_fault = true;
                            return WriteResult::Fault;
                        }

                        used = buffer.size() - body.size();
                    }
                }
            }

            if (!replica.checkpoint_each([&](const RecordType& record, std::uint32_t now) {
                    const auto size = encode(record, now, buffer.subspan(used));
                    if (!size)
                        return false;

                    used += *size;
                    return true;
                }) ||
                used != m_image_bytes) {
                m_fault = true;
                return WriteResult::Fault;
            }

            if (used != 0)
                m_journal.checkpoint(buffer.first(used));

            m_log_full = false;
            return WriteResult::Accepted;
        } catch (const BayouJournal::CapacityError&) {
            return WriteResult::Full;
        } catch (...) {
            m_fault = true;
            return WriteResult::Fault;
        }
    }

    /** Persist the compact image before retiring any live records. */
    template <journal_detail::CompactReplica ReplicaType>
    WriteResult compact(ReplicaType& replica, std::uint32_t archive_frontier,
                        typename ReplicaType::CanForget can_forget = nullptr, void* context = nullptr) noexcept {
        if (!m_owner || m_fault || m_owner != std::addressof(replica))
            return WriteResult::Fault;

        try {
            typename ReplicaType::Compaction snapshot;
            const auto preparation = replica.prepare_compaction(archive_frontier, snapshot, can_forget, context);
            if (preparation == Result::Waiting)
                return WriteResult::Waiting;

            if (preparation == Result::Full)
                return WriteResult::Full;

            if (preparation != Result::Applied) {
                m_fault = true;
                return WriteResult::Fault;
            }

            const auto buffer = std::span(m_scratch);
            write_prefix(buffer);
            buffer.front() = compact_format;
            auto remaining = buffer.subspan(prefix_bytes);
            if (!encode_compaction(snapshot, remaining))
                return WriteResult::Full;

            bool has_space = true;
            if (!replica.checkpoint_each_compacted(snapshot, [&](const RecordType& record, std::uint32_t now) {
                    const auto size = encode(record, now, remaining);
                    if (!size) {
                        has_space = false;
                        return false;
                    }

                    remaining = remaining.subspan(*size);
                    return true;
                })) {
                if (!has_space)
                    return WriteResult::Full;

                m_fault = true;
                return WriteResult::Fault;
            }

            const auto used = buffer.size() - remaining.size();
            if (!fits_image(used, m_reserve_bytes))
                return WriteResult::Full;

            m_journal.checkpoint(buffer.first(used));
            m_log_full = false;
            if (!replica.apply_compaction(snapshot)) {
                m_fault = true;
                return WriteResult::Fault;
            }

            m_image_bytes = used;
            m_commit_bytes = 0;
            m_compact_image = true;
            m_last_record_time = std::max(m_last_record_time, snapshot.now);
            return WriteResult::Accepted;
        } catch (const BayouJournal::CapacityError&) {
            return WriteResult::Full;
        } catch (...) {
            m_fault = true;
            return WriteResult::Fault;
        }
    }

    /** Visit the root backend's original admissions in durable order. */
    template <class Visitor> bool archive_each(Visitor&& visit) const {
        if ((!m_owner || m_fault) && !m_archive_identity_ready)
            throw std::runtime_error("Recover the Bayou native archive before scanning");

        bool seen = false;
        return m_journal.visit_history([&](bool checkpoint, std::span<const std::uint8_t> bytes) {
            if (!seen) {
                if (!matches_context(bytes, false))
                    throw std::runtime_error("Bayou native archive identity mismatch");

                if constexpr (SetupBytes > 0) {
                    if (!checkpoint || !matches_setup_frame(bytes))
                        throw std::runtime_error("Invalid initial Bayou archive setup checkpoint");
                } else {
                    if (checkpoint)
                        throw std::runtime_error("Missing initial Bayou archive admission");

                    bytes = bytes.subspan(context_bytes);
                }
            }

            seen = true;
            if (checkpoint)
                return true;

            const auto [packet, now] = decode_record(bytes);
            if (!bytes.empty())
                throw std::runtime_error("Multiple records in a Bayou native archive frame");

            return std::visit(
                [&](const auto& value) -> bool {
                    using Value = std::decay_t<decltype(value)>;
                    if constexpr (std::is_same_v<Value, Progress<Members>>)
                        throw std::runtime_error("Invalid progress packet in Bayou native archive");
                    else
                        return static_cast<bool>(visit(RecordType{value}, now));
                },
                packet);
        });
    }

    /// Bytes of the current image, the one `checkpoint` rewrites.
    std::size_t image_bytes() const {
        return m_image_bytes;
    }

    /// Bytes of the compact checkpoint that would replace the image if compaction retired nothing: the image without
    /// its commit records, with the compaction fields. A compaction that retires records writes fewer.
    std::size_t compact_image_bytes() const {
        return compact_image_bytes(m_image_bytes == 0 ? prefix_bytes : m_image_bytes, m_commit_bytes);
    }

    /// Bytes held back for the commits still owed to admitted operations, each at its own encoded size.
    std::size_t reserved_bytes() const {
        return m_reserve_bytes;
    }

    /**
     * Whether the last append was refused because the log, not the image, ran out of space: only then can rewriting
     * the image with `checkpoint` make room.
     */
    bool log_full() const {
        return m_log_full;
    }

    /** Receipt-clock lower bound for the caller's first live tick after recovery. */
    std::uint32_t last_record_time() const {
        return m_last_record_time;
    }

  private:
    Backend m_journal;
    Codec m_codec;
    std::uint32_t m_epoch;
    std::array<std::uint8_t, context_bytes> m_context{};
    [[no_unique_address]] std::array<std::uint8_t, SetupBytes> m_setup{};
    std::array<std::uint8_t, CheckpointBytes> m_scratch{};
    const void* m_owner = nullptr;
    std::size_t m_image_bytes = 0;
    std::size_t m_pending_commits = 0;
    /// `commit_reserve` summed over the pending operations.
    std::size_t m_reserve_bytes = 0;
    /// Commit records in the image; a compact checkpoint drops them.
    std::size_t m_commit_bytes = 0;
    /// Compaction fields of the replica type; zero for a replica that never compacts.
    std::size_t m_compaction_bytes = 0;
    /// Whether the image already carries the compaction fields.
    bool m_compact_image = false;
    std::uint32_t m_last_record_time = 0;
    bool m_fault = false;
    bool m_log_full = false;
    bool m_archive_identity_ready = false;

    static std::array<std::uint8_t, context_bytes> context_for(const Epoch<Members>& epoch, Origin local) {
        std::array<std::uint8_t, context_bytes> bytes{};
        bytes[0] = initial_format;
        bytes[1] = static_cast<std::uint8_t>(Members);
        bytes[2] = local;
        bytes[3] = epoch.authority;
        put_word(std::span(bytes).subspan(4, 4), epoch.epoch);
        for (std::size_t index = 0; index < Members; ++index)
            put_word(std::span(bytes).subspan(8 + 4 * index, 4), epoch.members[index]);

        return bytes;
    }

    static void put_word(std::span<std::uint8_t> bytes, std::uint32_t word) {
        for (unsigned index = 0; index < 4; ++index)
            bytes[index] = static_cast<std::uint8_t>(word >> (8 * index));
    }

    static std::uint32_t word(std::span<const std::uint8_t> bytes) {
        std::uint32_t result = 0;
        for (unsigned index = 0; index < 4; ++index)
            result |= static_cast<std::uint32_t>(bytes[index]) << (8 * index);

        return result;
    }

    bool matches_context(std::span<const std::uint8_t> bytes, bool compact) const {
        return bytes.size() >= context_bytes && bytes.front() == (compact ? compact_format : initial_format) &&
               std::equal(m_context.begin() + 1, m_context.end(), bytes.begin() + 1);
    }

    // The compact body uses little-endian words in this order, a class's state bytes as they are. A bound on
    // every read also covers configurations where the body cannot fit at all.
    template <class Snapshot, class Field> static bool compaction_fields(Snapshot& snapshot, Field&& field) {
        using State = std::remove_cvref_t<decltype(snapshot.committed_state)>;
        if constexpr (std::is_same_v<State, std::uint32_t>) {
            if (!field(snapshot.committed_state))
                return false;

        } else if constexpr (std::is_same_v<typename State::value_type, std::uint8_t>) {
            auto bytes = std::span(snapshot.committed_state);
            if (!field(bytes))
                return false;

        } else {
            for (auto& value : snapshot.committed_state)
                if (!field(value))
                    return false;
        }

        if (!field(snapshot.committed_count) || !field(snapshot.publication_revision) || !field(snapshot.now) ||
            !field(snapshot.greatest_id.origin) || !field(snapshot.greatest_id.sequence) ||
            !field(snapshot.greatest_timestamp))
            return false;

        for (std::size_t i = 0; i < Members; ++i) {
            auto& seal = snapshot.seals[i];
            if (!field(snapshot.retired_sequences[i]) || !field(snapshot.retired_timestamps[i]) ||
                !field(seal.origin) || !field(seal.sequence) || !field(seal.timestamp))
                return false;
        }

        for (std::size_t i = 0; i < snapshot.stable_values.size(); ++i) {
            if (!field(snapshot.stable_values[i]))
                return false;

            for (auto& component : snapshot.stable_components[i])
                if (!field(component))
                    return false;
        }

        return true;
    }

    template <class Snapshot> static bool encode_compaction(const Snapshot& snapshot, std::span<std::uint8_t>& output) {
        return compaction_fields(snapshot, [&](const auto& field) {
            using Value = std::decay_t<decltype(field)>;
            if constexpr (std::is_same_v<Value, std::optional<std::uint32_t>>) {
                if (output.size() < 8)
                    return false;

                put_word(output.first(4), field.has_value());
                put_word(output.subspan(4, 4), field.value_or(0));
                output = output.subspan(8);
            } else if constexpr (journal_detail::IsStateBytes<Value>::value) {
                if (output.size() < field.size())
                    return false;

                std::copy(field.begin(), field.end(), output.begin());
                output = output.subspan(field.size());
            } else {
                if (output.size() < 4)
                    return false;

                put_word(output.first(4), field);
                output = output.subspan(4);
            }

            return true;
        });
    }

    template <class Snapshot> static bool decode_compaction(Snapshot& snapshot, std::span<const std::uint8_t>& input) {
        return compaction_fields(snapshot, [&](auto& field) {
            using Value = std::decay_t<decltype(field)>;
            if constexpr (journal_detail::IsStateBytes<Value>::value) {
                if (input.size() < field.size())
                    return false;

                std::copy_n(input.begin(), field.size(), field.begin());
                input = input.subspan(field.size());
                return true;
            } else {
                if (input.size() < 4)
                    return false;

                const auto value = word(input.first(4));
                input = input.subspan(4);
                if constexpr (std::is_same_v<Value, std::optional<std::uint32_t>>) {
                    if (value > 1 || input.size() < 4)
                        return false;

                    const auto data = word(input.first(4));
                    input = input.subspan(4);
                    if (!value && data != 0)
                        return false;

                    field = value ? std::optional(data) : std::nullopt;
                } else {
                    if constexpr (std::is_same_v<Value, Origin>) {
                        if (value >= Members)
                            return false;
                    }

                    field = static_cast<Value>(value);
                }

                return true;
            }
        });
    }

    void write_prefix(std::span<std::uint8_t> bytes) const {
        std::copy(m_context.begin(), m_context.end(), bytes.begin());
        if constexpr (SetupBytes > 0) {
            bytes[context_bytes] = static_cast<std::uint8_t>(SetupBytes / 4);
            bytes[context_bytes + 1] = static_cast<std::uint8_t>(SetupBytes / 4 >> 8);
            std::ranges::copy(m_setup, bytes.begin() + context_bytes + 2);
        }
    }

    bool matches_setup_frame(std::span<const std::uint8_t> bytes) const
        requires(SetupBytes > 0)
    {
        if (bytes.size() != prefix_bytes || !matches_context(bytes, false))
            return false;

        const auto setup = bytes.subspan(context_bytes);
        return setup_count(setup) == SetupBytes / 4 && std::ranges::equal(setup.subspan(2, SetupBytes), m_setup);
    }

    bool matches_archived_setup() const
        requires(SetupBytes > 0)
    {
        bool matches = false;
        const auto verify = [&](bool checkpoint, std::span<const std::uint8_t> bytes) {
            matches = checkpoint && matches_setup_frame(bytes);
        };
        if constexpr (requires { m_journal.initial_frame(verify); }) {
            m_journal.initial_frame(verify);
            return matches;
        }

        return true;
    }

    bool matches_archived_admission() const
        requires(SetupBytes == 0)
    {
        bool matches = false;
        const auto verify = [&](bool checkpoint, std::span<const std::uint8_t> bytes) {
            if (checkpoint || !matches_context(bytes, false))
                return;

            auto record = bytes.subspan(context_bytes);
            const auto packet = decode_record(record).first;
            matches = record.empty() && (std::holds_alternative<typename Codec::Record>(packet) ||
                                         std::holds_alternative<Watermark>(packet));
        };
        if constexpr (requires { m_journal.initial_frame(verify); }) {
            m_journal.initial_frame(verify);
            return matches;
        }

        return true;
    }

    static std::size_t setup_count(std::span<const std::uint8_t> bytes) {
        return static_cast<std::size_t>(bytes[0]) | (static_cast<std::size_t>(bytes[1]) << 8);
    }

    bool decode_setup(std::span<const std::uint8_t> bytes) {
        if (setup_count(bytes) != SetupBytes / 4)
            return false;

        std::ranges::copy(bytes.subspan(2, SetupBytes), m_setup.begin());
        return true;
    }

    static bool fits_image(std::size_t used, std::size_t reserve) {
        return used <= CheckpointBytes && reserve <= CheckpointBytes - used;
    }

    /// Image bytes of the commit an operation will receive. Its position is not known yet, so it counts five bytes.
    std::size_t commit_reserve(OperationId id) const {
        std::array<std::uint8_t, Codec::max_commit_bytes> packet{};
        const Commit commit{.position = std::numeric_limits<std::uint32_t>::max() - 1, .id = id};
        return header_bytes + m_codec.encode(commit, packet).value_or(Codec::max_commit_bytes);
    }

    std::size_t compact_image_bytes(std::size_t image, std::size_t commits) const {
        return image - commits + (m_compact_image ? 0 : m_compaction_bytes);
    }

    template <class Snapshot> static std::size_t encoded_compaction_bytes() {
        const Snapshot snapshot{};
        std::size_t bytes = 0;
        compaction_fields(snapshot, [&](const auto& field) {
            using Value = std::decay_t<decltype(field)>;
            if constexpr (journal_detail::IsStateBytes<Value>::value)
                bytes += field.size();
            else
                bytes += std::is_same_v<Value, std::optional<std::uint32_t>> ? 8 : 4;

            return true;
        });

        return bytes;
    }

    std::optional<std::size_t> encode(const RecordType& record, std::uint32_t now,
                                      std::span<std::uint8_t> output) const {
        if (output.size() <= header_bytes)
            return std::nullopt;

        auto packet = output.subspan(header_bytes);
        const auto size = std::visit([&](const auto& value) { return m_codec.encode(value, packet); }, record);
        if (!size)
            return std::nullopt;

        output[0] = static_cast<std::uint8_t>(*size);
        output[1] = static_cast<std::uint8_t>(*size >> 8);
        put_word(output.subspan(2, 4), now);
        return header_bytes + *size;
    }

    std::pair<typename Codec::Packet, std::uint32_t> decode_record(std::span<const std::uint8_t>& input) const {
        if (input.size() <= header_bytes)
            throw std::runtime_error("Truncated Bayou native record");

        const auto length = static_cast<std::size_t>(input[0]) | (static_cast<std::size_t>(input[1]) << 8);
        if (length == 0 || length > input.size() - header_bytes)
            throw std::runtime_error("Invalid Bayou native record length");

        const auto now = word(input.subspan(2, 4));
        const auto packet = m_codec.decode(input.subspan(header_bytes, length));
        if (!packet)
            throw std::runtime_error("Invalid Bayou native packet");

        input = input.subspan(header_bytes + length);
        return {*packet, now};
    }

    /// A record encoded in the scratch buffer with the accounting it would leave.
    struct Staged {
        std::size_t bytes = 0; ///< Context prefix included.
        std::size_t image = 0;
        std::size_t pending = 0;
        std::size_t reserve = 0;
        std::size_t commits = 0;
    };

    /// Encode a record and check that the image and the compact checkpoint would both still fit with it.
    WriteResult stage(const RecordType& record, std::uint32_t now, Staged& out) noexcept {
        if (!m_owner || m_fault)
            return WriteResult::Fault;

        const auto scratch = std::span(m_scratch).first(record_bytes);
        const auto prefix = m_image_bytes == 0 ? context_bytes : 0;
        if (prefix != 0)
            std::copy(m_context.begin(), m_context.end(), scratch.begin());

        const auto size = encode(record, now, scratch.subspan(prefix));
        if (!size)
            return WriteResult::Full;

        Staged staged{.bytes = prefix + *size,
                      .image = m_image_bytes + prefix + *size,
                      .pending = m_pending_commits,
                      .reserve = m_reserve_bytes,
                      .commits = m_commit_bytes};
        if (const auto* operation = std::get_if<typename Codec::Record>(&record)) {
            ++staged.pending;
            staged.reserve += commit_reserve(operation->id);
        } else if (const auto* commit = std::get_if<Commit>(&record)) {
            const auto owed = commit_reserve(commit->id);
            if (staged.pending == 0 || staged.reserve < owed)
                return WriteResult::Fault;

            --staged.pending;
            staged.reserve -= owed;
            staged.commits += *size;
        }

        // The compact checkpoint must fit with this record too, or no later compaction could free the window.
        if (!fits_image(staged.image, staged.reserve) ||
            !fits_image(compact_image_bytes(staged.image, staged.commits), staged.reserve))
            return WriteResult::Full;

        out = staged;
        return WriteResult::Accepted;
    }

    WriteResult append(const RecordType& record, std::uint32_t now) noexcept {
        Staged staged;
        if (const auto result = stage(record, now, staged); result != WriteResult::Accepted)
            return result;

        try {
            m_journal.append(std::span(m_scratch).first(staged.bytes));
            m_image_bytes = staged.image;
            m_pending_commits = staged.pending;
            m_reserve_bytes = staged.reserve;
            m_commit_bytes = staged.commits;
            m_last_record_time = now;
            m_log_full = false;
            return WriteResult::Accepted;
        } catch (const BayouJournal::CapacityError&) {
            m_log_full = true;
            return WriteResult::Full;
        } catch (...) {
            m_fault = true;
            return WriteResult::Fault;
        }
    }
};

} // namespace bricks::tet::bayou
